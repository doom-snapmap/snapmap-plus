/* Source-level explorer tests. Optional doom=<folder> reads installed worlds in memory. */
#include <stdio.h>
#include <math.h>
#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_explorer_scene.h"
#include <psapi.h>
#pragma comment(lib, "psapi.lib")

static wchar_t game[MAX_PATH];
static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); ++failures; } } while (0)
void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return game; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{
    (void)generation; (void)rgba; (void)w; (void)h;
    return SH_PREVIEW_PUBLISHED;
}

static void put_u32(unsigned char *s, unsigned u)
{
    for (int k = 0; k < 4; ++k) s[k] = (unsigned char)(u >> (24 - k * 8));
}
static void put_f32(unsigned char *s, float x)
{
    unsigned u;
    memcpy(&u, &x, sizeof u);
    put_u32(s, u);
}
static float number_at(const unsigned char *s)
{
    unsigned u = 0;
    for (int k = 0; k < 4; ++k) u = u * 256 + s[k];
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}
static int fixture_case;
static int fixture(int kind, const char *name, size_t max, sh_imgpreview_record *rec,
                   unsigned char **bytes, size_t *n)
{
    (void)kind; (void)name; (void)max; (void)rec;
    unsigned char *data = (unsigned char *)calloc(1, fixture_case >= 8 && fixture_case <= 10 ? 2500000 :
                                                  fixture_case >= 38 ? 40000 : 8192);
    *bytes = data;
    data[0] = 0x1b; memcpy(data + 1, "LMB", 3); put_u32(data + 8, 1);
    unsigned char *p = data + 12;
    *p = 4; memcpy(p + 4, "mega", 4); p += 8;
    put_u32(p + 12, 2); p += 16;
    *p = 3; memcpy(p + 4, "top", 3); p += 7;
    *p = 4; memcpy(p + 4, "base", 4); p += 8;
    if (fixture_case >= 38 && fixture_case <= 40) {
        // Two rounded peaks separated by an inward fold. Split the finish
        // across both peaks and duplicate every vertex at the material seam.
        unsigned grid = fixture_case == 38 ? 4 : 8;
        unsigned count = grid * grid * 12;
        put_u32(p, count); put_u32(p + 4, count); p += 52;
        const unsigned dx[] = {0,0,1,0,1,1}, dy[] = {0,1,1,0,1,0};
        for (unsigned y = 0; y < grid; ++y) for (unsigned x = 0; x < grid*2; ++x) {
            for (unsigned k = 0; k < 6; ++k) {
                float u = 2.f*(x + dx[k])/grid - 2.f, v = 2.f*(y + dy[k])/grid - 1.f;
                float t = fabsf(u) - 1;
                put_f32(p, 512*u); put_f32(p + 4, 512*v);
                put_f32(p + 8, 512*(1 - t*t - v*v));
                // Flat per-facet normals remove all intra-triangle
                // variation. Only the neighboring bends reveal the peaks.
                if (fixture_case == 40) {
                    u = (2.f*x + 1)/grid - 2.f;
                    v = (2.f*y + 1)/grid - 1.f;
                    t = fabsf(u) - 1;
                }
                p[20] = (unsigned char)(128 + 50*t*(u < 0 ? -1 : 1));
                p[21] = (unsigned char)(128 + 50*v);
                p[22] = 220;
                p[41] = y >= grid/2;
                p += 48;
            }
        }
        for (unsigned i = 0; i < count; ++i) {
            p[0] = (unsigned char)(i >> 8); p[1] = (unsigned char)i; p += 2;
        }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case >= 29 && fixture_case <= 37) {
        // Two wings of a folded sheet, connected by an end wall. Vary
        // the gap, texture and coverage independently of the picker.
        int flat = fixture_case == 30, covered = fixture_case == 32;
        float width = fixture_case == 31 ? 0.3f : 0.1f;
        float y = 1 + width * (flat ? 1 : .96f), z = width * (flat ? 0 : .28f);
        float profile[][3] = {{0,0,0},{1,0,1},{y,z,1+width},{y+(flat?1:.8f),z+(flat?0:.6f),2+width}};
        unsigned idx[] = {0,2,1, 1,2,3, 4,6,5, 5,6,7, 2,0,4, 4,0,6, 8,10,9, 9,10,11};
        unsigned nv = covered ? 12 : 8, ni = covered ? 24 : 18;
        if (fixture_case == 34) {
            idx[18] = 2; idx[19] = 4; idx[20] = 3;
            ni = 21;
        }
        if (fixture_case == 35) {
            for (int i = 18; i < 24; ++i) idx[i] -= 6;
            ni = 24;
        }
        if (fixture_case == 36) ni = 12;
        if (fixture_case == 37) {
            // A folded housing with a narrow vent. The two lips join
            // along the back, but both ends of the vent must stay open.
            unsigned back[] = {0,1,6, 6,1,7};
            memcpy(idx+12, back, sizeof back);
        }
        put_u32(p, nv); put_u32(p + 4, ni); p += 52;
        for (unsigned i = 0; i < nv; ++i, p += 48) {
            unsigned row = (i < 8 ? i : i-6)/2;
            put_f32(p, 4.f*(i&1)); put_f32(p+4, profile[row][0]); put_f32(p+8, profile[row][1]);
            put_f32(p+32, 4.f*(i&1) + (fixture_case == 33 && row >= 2 ? 1.f : 0.f));
            put_f32(p+36, profile[row][2]);
            p[41] = i >= 8;
        }
        for (unsigned i = 0; i < ni; ++i) { p[1] = (unsigned char)idx[i]; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case == 25 || fixture_case == 26) {
        // A flush change of finish meets a same-finish right-angle bend.
        // Case 25 is a small bent prop. Case 26 extends into a room wall.
        float depth = fixture_case == 25 ? 16.f : 1300.f;
        float v[][3] = {{0,0,0},{0,16,0},{16,0,0},{16,16,0},
                        {16,0,0},{16,16,0},{32,0,0},{32,16,0},
                        {0,0,-depth},{0,16,-depth}};
        unsigned idx[] = {0,1,2,2,1,3, 4,5,6,6,5,7, 0,8,1,1,8,9};
        put_u32(p, 10); put_u32(p + 4, 18); p += 52;
        for (unsigned i = 0; i < 10; ++i) {
            for (int k = 0; k < 3; ++k) put_f32(p + 4 * k, v[i][k]);
            p[41] = i >= 4 && i < 8;
            p += 48;
        }
        for (unsigned i = 0; i < 18; ++i) { p[1] = (unsigned char)idx[i]; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case == 27 || fixture_case == 28) {
        // A short edge ends partway along a longer one. Offset the second
        // face in the negative control to leave a real gap between them.
        float x = fixture_case == 27 ? 0.f : -0.1f;
        float v[][3] = {{0,-2,0},{0,2,0},{4,0,0},{x,10,0},{x,-10,0},{-8,0,0}};
        put_u32(p, 6); put_u32(p + 4, 6); p += 52;
        for (unsigned i = 0; i < 6; ++i) {
            for (int k = 0; k < 3; ++k) put_f32(p + 4 * k, v[i][k]);
            p += 48;
        }
        for (unsigned i = 0; i < 6; ++i) { p[1] = (unsigned char)i; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case >= 21 && fixture_case <= 24) {
        // Two copies of a quad with independent vertices and UVs. Rotate
        // the second set of indices, leaving the shared diagonal intact.
        static const int order[] = {0,2,1, 1,2,3, 2,1,0, 3,1,2};
        put_u32(p, 12); put_u32(p + 4, 12); p += 52;
        for (unsigned i = 0; i < 12; ++i) {
            int v = order[fixture_case == 23 && i >= 6 ? 17-i : i];
            put_f32(p, 2.f * (v & 1)); put_f32(p + 4, (float)(v & 2));
            put_f32(p + 8, fixture_case == 24 && i >= 6 ? -0.04f : 0.f);
            put_f32(p + 32, (float)i);
            p[41] = fixture_case == 22 && (i/3)%2;
            p += 48;
        }
        for (unsigned i = 0; i < 12; ++i) { p[1] = (unsigned char)i; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case >= 18 && fixture_case <= 20) {
        // A square insert and a frame welded to a distant floor. Remove one
        // tile or add competing faces to turn a closed seam into a disputed one.
        unsigned char *header = p;
        p += 52;
        unsigned nverts = 0;
        for (int i = 0; i < 10; ++i) {
            if (i == 7 && fixture_case == 19) continue;
            float x = 32.f * ((i == 9 ? 1 : i % 3) - 1.5f);
            float y = 32.f * ((i == 9 ? -1 : i / 3) - 1.5f);
            const unsigned order[] = {0,2,1,1,2,3};
            for (unsigned k = 0; k < 6; ++k, p += 48) {
                put_f32(p, x + 32 * (order[k] & 1));
                put_f32(p + 4, i == 9 && !(order[k] & 2) ? -1200.f : y + 32 * (order[k] >> 1));
                p[41] = i != 4 && i != 9;
                ++nverts;
            }
        }
        if (fixture_case == 20) {
            for (int z = 1; z <= 2; ++z) for (int k = 0; k < 3; ++k, p += 48) {
                put_f32(p, k == 0 ? -16.f : 16.f);
                put_f32(p + 4, 16);
                put_f32(p + 8, k == 2 ? z * 5.f : 0.f);
                p[41] = 1;
                ++nverts;
            }
        }
        put_u32(header, nverts); put_u32(header + 4, nverts);
        for (unsigned i = 0; i < nverts; ++i) { p[1] = (unsigned char)i; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case >= 11 && fixture_case <= 17) {
        // Duplicate the first triangle with the same source indices. Round a copy of
        // its diagonal across a spatial hash boundary in the adjoining finish.
        float delta = fixture_case == 12 ? 0.02f : -0.001f;
        float v[][3] = {{0,0,0},{0,2,0},{2,0,0},{2+delta,0,0},{delta,2,0},{2,2,0},
                        {2,0,-0.001f},{0,2,-0.001f},{2,2,-1}};
        if (fixture_case == 13) v[4][1] += 0.01f;  // only one endpoint agrees
        if (fixture_case == 14) {
            v[5][0] = v[5][1] = 0;
            for (unsigned i = 3; i < 6; ++i) v[i][2] = -0.001f;
        }
        unsigned idx[] = {0,1,2,3,4,5,0,1,2,6,7,8};
        if (fixture_case == 15) { idx[3] = 4; idx[4] = 3; } // same edge direction
        unsigned ni = fixture_case == 16 ? 12 : 9; // two plausible partners
        put_u32(p, 9); put_u32(p + 4, ni); p += 52;
        for (unsigned i = 0; i < 9; ++i) {
            for (int k = 0; k < 3; ++k) put_f32(p + 4 * k, v[i][k]);
            p[41] = i >= 3 && fixture_case != 17;
            p += 48;
        }
        for (unsigned i = 0; i < ni; ++i) { p[1] = (unsigned char)idx[i]; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case >= 8 && fixture_case <= 10) {
        // A continuous plane below and above the ordinary work limit. Duplicate
        // the indices in the last fixture to exercise a large repeated surface.
        unsigned side = fixture_case == 8 ? 130 : 182, stride = side + 1;
        unsigned cells = side * side * (fixture_case == 10 ? 2 : 1);
        put_u32(p, stride * stride); put_u32(p + 4, cells * 6); p += 52;
        for (unsigned i = 0; i < stride * stride; ++i) {
            put_f32(p, (i % stride) * 0.25f); put_f32(p + 4, (i / stride) * 0.25f);
            p[22] = 255; p += 48;
        }
        for (unsigned i = 0; i < cells; ++i) {
            unsigned start = ((i / side) % side) * stride + i % side;
            unsigned offsets[] = {0,stride,1,1,stride,stride + 1};
            for (unsigned j = 0; j < 6; ++j) {
                unsigned index = start + offsets[j];
                p[0] = (unsigned char)(index >> 8); p[1] = (unsigned char)index; p += 2;
            }
        }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case == 7) {
        /* A two-finish panel, two details, an occluding floor and a distant wall-sized sheet. */
        static const float slabs[][4] = {{-30,-30,60,0}, {46,0,4,0}, {68,0,4,0}, {-40,-40,80,12}, {3000,0,2048,0}};
        put_u32(p, 30); put_u32(p + 4, 30); p += 52;
        for (int i = 0; i < 30; ++i) {
            const float *slab = slabs[i / 6];
            const int corners[] = {0,2,1,2,3,1};
            int v = corners[i % 6];
            put_f32(p, slab[0] + (v & 1) * slab[2]);
            put_f32(p + 4, slab[1] + (v >> 1) * slab[2]);
            put_f32(p + 8, slab[3]);
            p[41] = i >= 3;
            p += 48;
        }
        for (int i = 0; i < 30; ++i) { p[1] = (unsigned char)i; p += 2; }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (fixture_case == 6) {
        /* A tiled plane with a split index seam between adjacent patches. */
        put_u32(p, 2 * 5 * 9); put_u32(p + 4, 2 * 4 * 8 * 6); p += 52;
        for (int part = 0; part < 2; ++part) for (int i = 0; i < 45; ++i) {
            float x = (float)(i % 5), y = (float)(i / 5);
            put_f32(p, x + part * 4); put_f32(p + 4, y);
            put_f32(p + 32, x); put_f32(p + 36, y);
            p[22] = 255; p[41] = (unsigned char)part;
            p += 48;
        }
        for (int part = 0; part < 2; ++part) for (int i = 0; i < 40; ++i) {
            if (i % 5 == 4) continue;
            const int indices[] = {0,5,1,1,5,6};
            for (int j = 0; j < 6; ++j) { p[1] = (unsigned char)(part * 45 + i + indices[j]); p += 2; }
        }
        *n = p + 32 - data;
        return SH_IMGPREVIEW_READ_OK;
    }
    put_u32(p, 9); put_u32(p + 4, 9); p += 52;
    /* Two adjacent faces split at a UV seam, one occluded face below them. */
    const float pos[9][3] = {
        {0,0,0}, {0,2,0}, {2,0,0}, {0,2,0}, {2,2,0}, {2,0,0},
        {0,0,-1}, {0,2,-1}, {2,0,-1}
    };
    for (int i = 0; i < 9; ++i) {
        for (int j = 0; j < 3; ++j) put_f32(p + j * 4, pos[i][j]);
        put_f32(p + 12, 0.5f); put_f32(p + 32, 1.25f); put_f32(p + 36, -2.5f);
        p[22] = 255; p[41] = (unsigned char)(i >= 6);
        if (fixture_case == 1 && i == 1) p[41] = 1;
        if (fixture_case == 2 && i == 0) p[41] = 2;
        if (fixture_case == 3 && i == 2) put_u32(p, 0x7fc00000);
        p += 48;
    }
    for (int i = 0; i < 9; ++i) { p[1] = (unsigned char)i; p += 2; }
    if (fixture_case == 4) p[-1] = 9;
    *n = p + 32 - data;
    if (fixture_case == 5) --*n;
    return SH_IMGPREVIEW_READ_OK;
}

static sh_asset_request request;
static sh_text_buf binary;
static const char *invoke(const char *json, int success)
{
    static sh_text_buf reply;
    free(reply.p); free(binary.p);
    memset(&reply, 0, sizeof reply); memset(&binary, 0, sizeof binary);
    char why[256] = { 0 };
    sh_json_object args = { 0 };
    CHECK(sh_json_parse_object(json, strlen(json), 16, &args));
    request.args = &args;
    request.binary = &binary;
    int ok = sh_explorer_scene(&request, &reply, why, sizeof why);
    if (ok != success) fprintf(stderr, "%s -> %s\n", json, ok ? reply.p : why);
    CHECK(ok == success);
    if (ok) CHECK(sh_json_validate(reply.p, reply.n, 16, NULL));
    else CHECK(why[0]);
    sh_json_object_free(&args);
    request.args = NULL;
    return reply.p ? reply.p : "";
}
static unsigned field(const char *reply, const char *key)
{
    const char *p = strstr(reply, key);
    if (!p || !(p = strchr(p, ':'))) return UINT_MAX;
    return (unsigned)strtoul(p + 1, NULL, 10);
}
static int visits;
static const float *painted;
static unsigned char cushion[127 * 3][12];

// Every interior edge has one reverse. The only free edges on a repaired
// cushion form one 21-edge outer rim, with no little loops at the corners.
static void check_cushion_rim(void)
{
    if (visits != 127) { CHECK(0); return; }
    int next[127*3], count = 0, start = -1;
    for (int i = 0; i < 127*3; ++i) {
        next[i] = i%3 == 2 ? i-2 : i+1;
    }
    int open[127*3] = {0};
    for (int i = 0; i < 127*3; ++i) {
        int partners = 0;
        for (int j = 0; j < 127*3; ++j) {
            if (i == j) continue;
            if (!memcmp(cushion[i], cushion[next[j]], 12) && !memcmp(cushion[next[i]], cushion[j], 12))
                ++partners;
            CHECK(memcmp(cushion[i], cushion[j], 12) || memcmp(cushion[next[i]], cushion[next[j]], 12));
        }
        CHECK(partners <= 1);
        if (!partners) { open[i] = 1; start = i; ++count; }
    }
    if (count != 21) { CHECK(0); return; }
    int at = start;
    while (count--) {
        open[at] = 0;
        int end = next[at];
        if (!count) { CHECK(!memcmp(cushion[end], cushion[start], 12)); break; }
        at = -1;
        for (int j = 0; j < 127*3; ++j)
            if (open[j] && !memcmp(cushion[end], cushion[j], 12)) { CHECK(at < 0); at = j; }
        if (at < 0) { CHECK(0); break; }
    }
}
static int check_face(void *ctx, const char *mat, const unsigned char *a, const unsigned char *b,
                      const unsigned char *c, unsigned uv)
{
    // The standalone light and frosted glass use the non-atlas UV field.
    int direct = ctx && (*(int *)ctx == 4 || (*(int *)ctx == 3 && !strcmp(mat, "textures/sfx/uac_light_white")));
    CHECK(uv == (direct ? 12u : 32u));
    if (painted) {
        const unsigned char *corners[] = {a, b, c};
        for (unsigned k = 0; k < 3; ++k) for (unsigned axis = 0; axis < 3; ++axis)
            CHECK(number_at(corners[k] + axis * 4) == painted[visits * 9 + k * 3 + axis]);
    }
    if (ctx && *(int *)ctx == 5) {
        CHECK(!strcmp(mat, "textures/whitecollar/chair_fabric"));
        if (visits < 127) {
            memcpy(cushion[3*visits], a, 12);
            memcpy(cushion[3*visits+1], b, 12);
            memcpy(cushion[3*visits+2], c, 12);
        }
    } else if (ctx && *(int *)ctx == 4) {
        CHECK(!strcmp(mat, "textures/glass/argent/glass_interior_dirty_frosted_argent"));
    } else if (ctx && *(int *)ctx == 3) {
        CHECK(!strcmp(mat, "textures/industrial/walls/ind_panels_steel") ||
              !strcmp(mat, "textures/industrial/walls/panel_maint_tall_1_gray") ||
              !strcmp(mat, "textures/industrial/walls/panel_maint_1_steel") ||
              !strcmp(mat, "textures/sfx/uac_light_white") ||
              !strcmp(mat, "textures/whitecollar/wc_greeble_d3_5"));
    } else if (ctx && *(int *)ctx == 2) {
        CHECK(!strcmp(mat, "textures/industrial/floors/res_ops_grate_floor_tile_01") ||
              !strcmp(mat, "textures/industrial/walls/ind_panels_steel"));
    } else if (ctx) {
        CHECK(!strcmp(mat, "models/mapobjects/prop/arcademachine"));
        CHECK(number_at(a + 4) < 2953.6626f && number_at(b + 4) < 2953.6626f && number_at(c + 4) < 2953.6626f);
    } else if (fixture_case >= 7) {
        CHECK(!strcmp(mat, "top") || !strcmp(mat, "base"));
    } else {
        CHECK(!strcmp(mat, "top"));
        CHECK(number_at(a + uv) == 1.25f);
    }
    ++visits;
    return 1;
}
static void exact(unsigned revision, unsigned expected, int installed)
{
    char args[128], why[256] = { 0 };
    sh_json_object obj = { 0 };
    sprintf_s(args, sizeof args, "{\"session\":7,\"revision\":%u}", revision);
    CHECK(sh_json_parse_object(args, strlen(args), 16, &obj));
    request.args = &obj;
    visits = 0;
    int ok = sh_explorer_faces(&request, check_face, installed ? &installed : NULL, why, sizeof why);
    CHECK(ok == (expected != 0));
    CHECK((unsigned)visits == expected);
    sh_json_object_free(&obj);
    request.args = NULL;
}
#define OPEN "{\"session\":7,\"op\":\"open\"}"
#define CLOSE "{\"session\":7,\"op\":\"close\"}"
#define EYE "\"origin\":[0.5,0.5,2],\"dir\":[0,0,-1]"
#define HIT "{\"session\":7,\"op\":\"hit\"," EYE "}"
#define SELECT "{\"session\":7,\"op\":\"select\"," EYE ",\"mode\":"
#define EDIT(x) "{\"session\":7,\"op\":\"edit\",\"cmd\":\"" x "\"}"
#define VIEW "{\"session\":7,\"op\":\"view\",\"origin\":[1,1,1],\"budget\":400000,\"vp\":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]}"

static unsigned grid_view(unsigned distance, unsigned lod)
{
    char cmd[384];
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"view\",\"flight\":true,\"origin\":[4,4,%u],"
              "\"focal\":600,\"vp\":[0.1,0,0,0,0,0.1,0,0,0,0,1,0,0,0,0,1]}", distance);
    const char *v = invoke(cmd, 1);
    CHECK(field(v, "\"lod\"") == lod && !field(v, "\"leaf\""));
    return field(v, "\"id\"");
}
static unsigned grid_packet(unsigned id)
{
    char cmd[160];
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"revision\":1,\"op\":\"chunk\",\"ids\":[%u]}", id);
    const char *s = invoke(cmd, 1);
    unsigned nv = field(s, "\"vertices\""), ni = field(s, "\"indices\"");
    CHECK(nv && nv <= 90 && ni && ni <= 384 && binary.n == nv * 24 + ni * 4);
    if (!nv || nv > 90 || ni > 384 || binary.n != nv * 24 + ni * 4) return 0;
    CHECK(strstr(s, "\"top\"") && strstr(s, "\"base\""));
    const float *p = (float *)binary.p, *uv = p + nv * 3;
    const unsigned *idx = (unsigned *)(binary.p + nv * 24);
    int boundary = 0;
    for (unsigned i = 0; i < nv; ++i) {
        float u = uv[2 * i], v = uv[2 * i + 1];
        CHECK(p[i * 3 + 1] == v && (p[i * 3] == u || p[i * 3] == u + 4));
        if (u == 0 || u == 4 || v == 0 || v == 8) ++boundary;
    }
    CHECK(boundary == 48);
    float area = 0;
    for (unsigned i = 0; i < ni; i += 3) {
        if (idx[i] >= nv || idx[i + 1] >= nv || idx[i + 2] >= nv) { CHECK(0); break; }
        const float *a = p + 3 * idx[i], *b = p + 3 * idx[i+1], *c = p + 3 * idx[i+2];
        float twice = (b[1]-a[1]) * (c[0]-a[0]) - (c[1]-a[1]) * (b[0]-a[0]);
        CHECK(twice > 0);
        area += twice;
    }
    CHECK(area == 128);
    return ni / 3;
}
static void levels(void)
{
    fixture_case = 6;
    CHECK(field(invoke(OPEN, 1), "\"triangles\"") == 128);
    unsigned full = grid_packet(grid_view(260, 0));
    unsigned mid = grid_packet(grid_view(800, 1));
    grid_view(550, 1);
    grid_view(500, 0);
    grid_view(550, 0);
    unsigned distant = grid_packet(grid_view(2400, 2));
    grid_view(1700, 2);
    grid_view(1500, 1);
    printf("grid %u -> %u -> %u faces\n", full, mid, distant);
    CHECK(full == 128 && mid < full && distant < mid);
    CHECK(grid_packet(grid_view(120, 0)) == full);
    // The panel is one prop, while Refine can pick just one of its two finishes.
    CHECK(field(invoke("{\"session\":7,\"op\":\"preview\"," EYE ",\"mode\":\"connected\"}", 1), "\"count\"") == 64);
    CHECK(field(invoke(SELECT "\"object\"}", 1), "\"count\"") == 128);
    grid_view(2500, 0);
    invoke("{\"session\":7,\"op\":\"chunk\",\"revision\":2,\"ids\":[16777216]}", 0);
    invoke(CLOSE, 1);
}

static void targeting(void)
{
    invoke(OPEN, 1);
    const char *s = invoke("{\"session\":7,\"op\":\"preview\"," EYE ",\"mode\":\"object\"}", 1);
    unsigned token = field(s, "\"token\"");
    CHECK(token == 1 && field(s, "\"count\"") == 2 && binary.n == 72);
    char cmd[512];
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\","
              "\"origin\":[1.5,1.5,2],\"dir\":[0,0,-1],\"current\":%u}", token);
    s = invoke(cmd, 1);
    CHECK(field(s, "\"token\"") == token && strstr(s, "\"reuse\":true") && binary.n == 0);
    // Wrong mode, different hit behind the front plane, stale or unknown ID.
    invoke(SELECT "\"face\",\"revision\":1,\"token\":1}", 0);
    invoke("{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"origin\":[0.5,0.5,-0.1],"
           "\"dir\":[0,0,-1],\"revision\":1,\"token\":1}", 0);
    invoke(SELECT "\"object\",\"revision\":1,\"token\":33}", 0);
    exact(1, 0, 0);
    /* Independent previews must keep the displayed token alive. */
    for (unsigned i = 0; i < 4; ++i) {
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\"," EYE
                  ",\"mode\":\"connected\",\"current\":1}");
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == 2);
    }
    s = invoke(SELECT "\"object\",\"revision\":1,\"token\":1}", 1);
    CHECK(field(s, "\"count\"") == 2);
    exact(2, 2, 0);
    invoke(SELECT "\"object\",\"revision\":2,\"token\":1}", 0);
    invoke(CLOSE, 1);
}

static void free_selection(void)
{
    fixture_case = 7;
    invoke(OPEN, 1);
#define LOOK_AT(point) "\"origin\":[" point "],\"dir\":[0,0,-1]"
#define AIM_AT(point) "{\"session\":7,\"op\":\"preview\"," LOOK_AT(point)
#define PICK_AT(point) "{\"session\":7,\"op\":\"select\"," LOOK_AT(point)
#define REFINE ",\"mode\":\"connected\""
    const char *s = invoke(AIM_AT("0,1,20") ",\"mode\":\"object\"}", 1);
    CHECK(strstr(s, "\"surface\":true") && field(s, "\"count\"") == 2 && binary.n == 72);
    CHECK(field(invoke(PICK_AT("0,1,20") ",\"mode\":\"object\"}", 1), "\"count\"") == 2);
    s = invoke(PICK_AT("10,10,5") ",\"mode\":\"object\"}", 1);
    CHECK(field(s, "\"count\"") == 2 && strstr(s, "\"top\"") && strstr(s, "\"base\""));
    // A connected-part correction stops at the material seam of the same two-face object.
    CHECK(field(invoke(AIM_AT("10,10,5") REFINE "}", 1), "\"count\"") == 1);
    CHECK(field(invoke(PICK_AT("47,1,5") REFINE ",\"combine\":\"add\"}", 1), "\"count\"") == 4);
    // The third part extends beyond the first one's bounds, and the sheet spans over 1,024 units.
    CHECK(field(invoke(PICK_AT("69,1,5") REFINE ",\"combine\":\"add\"}", 1), "\"count\"") == 6);
    CHECK(field(invoke(PICK_AT("0,1,20") REFINE ",\"combine\":\"add\"}", 1), "\"count\"") == 8);
    s = invoke(AIM_AT("3100,1,500") ",\"mode\":\"object\"}", 1);
    CHECK(field(s, "\"count\"") == 2 && binary.n == 72);
    unsigned token = field(s, "\"token\""), rev = field(s, "\"revision\"");
    char cmd[384];
    sprintf_s(cmd, sizeof cmd, PICK_AT("3100,1,500") ",\"mode\":\"object\",\"combine\":\"add\","
              "\"token\":%u,\"revision\":%u}", token, rev);
    s = invoke(cmd, 1);
    CHECK(field(s, "\"count\"") == 10);
    exact(field(s, "\"revision\""), 10, 0);
    invoke(cmd, 0);
    s = invoke(PICK_AT("3100,1,500") ",\"mode\":\"object\",\"combine\":\"add\"}", 1);
    CHECK(field(s, "\"count\"") == 10 && field(s, "\"revision\"") == rev + 1);
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == 8);
    CHECK(field(invoke(EDIT("redo"), 1), "\"count\"") == 10);
    CHECK(field(invoke(PICK_AT("3100,1,5") ",\"mode\":\"object\",\"combine\":\"remove\"}", 1), "\"count\"") == 8);
    s = invoke(AIM_AT("69,1,5") ",\"mode\":\"triangle\"}", 1);
    CHECK(field(s, "\"count\"") == 1 && binary.n == 36);
    CHECK(field(invoke(PICK_AT("69,1,5") ",\"mode\":\"triangle\",\"combine\":\"remove\"}", 1), "\"count\"") == 7);
    CHECK(field(invoke(PICK_AT("69,1,5") ",\"mode\":\"triangle\",\"combine\":\"add\"}", 1), "\"count\"") == 8);
    CHECK(field(invoke(PICK_AT("69,1,5") ",\"mode\":\"object\"}", 1), "\"count\"") == 2);
    invoke(CLOSE, 1);

    for (fixture_case = 8; fixture_case <= 10; ++fixture_case) {
        invoke(OPEN, 1);
        s = invoke(AIM_AT("0.37,0.31,5") ",\"mode\":\"object\"}", 1);
        unsigned n = field(s, "\"count\"");
        CHECK(binary.n == n * 36 && n);
        if (fixture_case == 8) CHECK(n == 33800);
        else CHECK(n == (fixture_case == 9 ? 66248 : 132496));
        CHECK(!strstr(s, "\"patch\""));
        sprintf_s(cmd, sizeof cmd, PICK_AT("0.37,0.31,5") ",\"mode\":\"object\",\"token\":%u,\"revision\":1}",
                  field(s, "\"token\""));
        float *copy = (float *)malloc(binary.n);
        if (!copy || binary.n != n * 36) { CHECK(0); free(copy); break; }
        memcpy(copy, binary.p, binary.n);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == n);
        if (field(s, "\"count\"") == n) {
            painted = copy;
            exact(field(s, "\"revision\""), n, 0);
            painted = NULL;
        }
        free(copy);
        invoke(CLOSE, 1);
    }
#undef REFINE
}

static void enclosed_inserts(void)
{
    for (fixture_case = 18; fixture_case <= 20; ++fixture_case) {
        invoke(OPEN, 1);
        unsigned expected = fixture_case == 18 ? 18 : 2;
        const char *s = invoke(SELECT "\"object\"}", 1);
        CHECK(field(s, "\"count\"") == expected);
        CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 2);
        invoke(EDIT("clear"), 1);
        s = invoke("{\"session\":7,\"op\":\"select\",\"origin\":[32,1,2],\"dir\":[0,0,-1],\"mode\":\"object\"}", 1);
        unsigned frame = fixture_case == 19 ? 14 : 16;
        CHECK(field(s, "\"count\"") == (fixture_case == 18 ? expected : frame));
        invoke(CLOSE, 1);
    }
}

static void curved_peaks(void)
{
    for (fixture_case = 38; fixture_case <= 40; ++fixture_case) {
        unsigned half = fixture_case == 38 ? 32 : 128;
        invoke(OPEN, 1);
        const char *s = invoke("{\"session\":7,\"op\":\"preview\",\"mode\":\"object\","
                               "\"origin\":[-410,-81,900],\"dir\":[0,0,-1]}", 1);
        CHECK(field(s, "\"count\"") == half);
        unsigned token = field(s, "\"token\"");
        char cmd[320];
        const char *aim = "\"mode\":\"object\",\"origin\":[-410,-81,900],\"dir\":[0,0,-1]";
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",%s,\"scale\":-1}", aim);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") > 0 && field(s, "\"count\"") < half);
        unsigned finer = field(s, "\"token\"");
        CHECK(finer != token);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",%s,\"token\":%u,\"revision\":1}", aim,finer);
        invoke(cmd, 0);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",%s,\"scale\":1}", aim);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == half*2 && field(s, "\"token\"") != token);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\","
                  "\"origin\":[-802,126,900],\"dir\":[0,0,-1],\"token\":%u,\"revision\":1}", token);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == half && strstr(s, "\"top\"") && strstr(s, "\"base\""));
        s = invoke("{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"combine\":\"add\","
                   "\"origin\":[632,52,900],\"dir\":[0,0,-1]}", 1);
        CHECK(field(s, "\"count\"") == half*2);
        invoke(EDIT("clear"), 1);
        s = invoke("{\"session\":7,\"op\":\"select\",\"mode\":\"object\","
                   "\"origin\":[489,146,900],\"dir\":[0,0,-1]}", 1);
        CHECK(field(s, "\"count\"") == half);
        CHECK(field(invoke(EDIT("hide"), 1), "\"hidden\"") == half);
        CHECK(strstr(invoke("{\"session\":7,\"op\":\"preview\",\"mode\":\"object\","
                            "\"origin\":[489,146,900],\"dir\":[0,0,-1]}", 1), "\"hit\":false"));
        invoke(EDIT("restore"), 1);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",%s,\"combine\":\"toggle\",\"scale\":1}", aim);
        CHECK(field(invoke(cmd,1), "\"count\"") == 2*half);
        CHECK(field(invoke(cmd,1), "\"count\"") == 0);
        CHECK(field(invoke(cmd,1), "\"count\"") == 2*half);
        invoke(CLOSE, 1);
    }
}

static void surface_junctions(void)
{
    for (fixture_case = 25; fixture_case <= 26; ++fixture_case) {
        invoke(OPEN, 1);
        unsigned expected = fixture_case == 25 ? 6 : 4;
        const char *s = invoke(SELECT "\"object\"}", 1);
        CHECK(field(s, "\"count\"") == expected && strstr(s, "\"base\""));
        exact(field(s, "\"revision\""), expected, 0);
        invoke(EDIT("clear"), 1);
        s = invoke("{\"session\":7,\"op\":\"select\",\"origin\":[21,5,3],\"dir\":[0,0,-1],\"mode\":\"object\"}", 1);
        CHECK(field(s, "\"count\"") == expected);
        s = invoke("{\"session\":7,\"op\":\"select\",\"origin\":[5,5,-5],\"dir\":[-1,0,0],\"mode\":\"object\"}", 1);
        CHECK(field(s, "\"count\"") == (fixture_case == 25 ? 6u : 2u));
        s = invoke(SELECT "\"connected\"}", 1);
        CHECK(field(s, "\"count\"") == 4 && !strstr(s, "\"base\""));
        invoke(CLOSE, 1);
    }
    for (fixture_case = 27; fixture_case <= 28; ++fixture_case) {
        invoke(OPEN, 1);
        unsigned expected = fixture_case == 27 ? 2 : 1;
        CHECK(field(invoke(SELECT "\"object\"}", 1), "\"count\"") == expected);
        invoke(EDIT("clear"), 1);
        const char *s = invoke("{\"session\":7,\"op\":\"select\",\"origin\":[-1,0,3],\"dir\":[0,0,-1],\"mode\":\"object\"}", 1);
        CHECK(field(s, "\"count\"") == expected);
        CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 1);
        invoke(CLOSE, 1);
    }
}

static void reindexed_faces(void)
{
    for (fixture_case = 21; fixture_case <= 24; ++fixture_case) {
        invoke(OPEN, 1);
        // Opposite winding and offset layers must not collapse into one quad.
        unsigned expected = fixture_case == 21 ? 4 : 2;
        CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == expected);
        if (fixture_case <= 22) {
            const char *s = invoke(SELECT "\"object\"}", 1);
            CHECK(field(s, "\"count\"") == 4);
            exact(field(s, "\"revision\""), 4, 0);
        }
        invoke(CLOSE, 1);
    }
}

static void rounded_seams(void)
{
    for (fixture_case = 11; fixture_case <= 17; ++fixture_case) {
        invoke(OPEN, 1);
        unsigned expected = fixture_case == 11 || fixture_case == 17 ? 3 : 2;
        const char *s = invoke("{\"session\":7,\"op\":\"preview\"," EYE ",\"mode\":\"object\"}", 1);
        CHECK(field(s, "\"count\"") == expected && binary.n == expected * 36);
        CHECK(field(invoke(SELECT "\"object\"}", 1), "\"count\"") == expected);
        CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == (fixture_case == 17 ? 3u : 2u));
        invoke(CLOSE, 1);
    }
}

static void automatic_repairs(void)
{
    for (fixture_case = 29; fixture_case <= 34; ++fixture_case) {
        invoke(OPEN, 1);
        unsigned original = fixture_case == 34 ? 7 : 6;
        unsigned total = fixture_case == 29 || fixture_case == 34 ? 8 : 6;
        CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == original);
        // The first packet after a click already contains selected repairs.
        const char *s = invoke("{\"session\":7,\"op\":\"chunk\",\"revision\":2,\"ids\":[0]}", 1);
        CHECK(field(s, "\"indices\"") == (fixture_case == 32 ? 8 : total) * 3);
        CHECK(field(s, "\"count\"") == total * 3 && strstr(s, "\"selected\":true"));
        CHECK(field(invoke(VIEW, 1), "\"count\"") == (fixture_case == 32 ? 8 : total));
        exact(2, total, 0);
        if (fixture_case == 29) {
            // Aim straight through the original gap. The new strip should
            // keep its owner under the pointer without a second upload.
            s = invoke(AIM_AT("1,1.025,2") ",\"mode\":\"object\"}", 1);
            CHECK(strstr(s, "\"recolor\":true") && field(s, "\"count\"") == 6 && !binary.n);
            unsigned token = field(s, "\"token\"");
            char pick[256];
            sprintf_s(pick, sizeof pick, PICK_AT("1,1.025,2") ",\"mode\":\"object\",\"revision\":2,\"token\":%u}", token);
            CHECK(field(invoke(pick, 1), "\"count\"") == 6);
            s = invoke(AIM_AT("1,1.025,2") ",\"mode\":\"connected\"}", 1);
            CHECK(strstr(s, "\"recolor\":true") && !binary.n);
            // Individual triangle edits stay anchored to authored faces.
            CHECK(strstr(invoke(AIM_AT("1,1.025,2") ",\"mode\":\"triangle\"}", 1), "\"hit\":false"));
        }
        s = invoke("{\"session\":7,\"op\":\"chunk\",\"revision\":2,\"ids\":[0],\"isolate\":true}", 1);
        CHECK(field(s, "\"indices\"") == total * 3);
        CHECK(!strstr(s, "\"base\""));
        CHECK(field(invoke(SELECT "\"triangle\"}", 1), "\"count\"") == 1);
        exact(3, 1, 0);
        CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == original);
        exact(4, total, 0);
        if (fixture_case == 29) {
            CHECK(field(invoke(EDIT("hide"), 1), "\"hidden\"") == original);
            CHECK(strstr(invoke(VIEW, 1), "\"chunks\":[]"));
            exact(5, total, 0);
            invoke(EDIT("restore"), 1);
            CHECK(field(invoke(VIEW, 1), "\"count\"") == total);
            invoke(EDIT("clear"), 1);
            CHECK(field(invoke(VIEW, 1), "\"count\"") == original);
        }
        invoke(CLOSE, 1);
    }

    // A hole cut intentionally through a complete strip stays open.
    fixture_case = 35;
    invoke(OPEN, 1);
    CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 8);
    CHECK(field(invoke(PICK_AT("1,1.025,2") ",\"mode\":\"triangle\",\"combine\":\"remove\"}", 1),
                "\"count\"") == 7);
    exact(3, 7, 0);
    invoke(CLOSE, 1);

    // Multi-selection must never sew two unrelated strips together.
    fixture_case = 36;
    invoke(OPEN, 1);
    CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 2);
    CHECK(field(invoke(PICK_AT("1,1.5,2") ",\"mode\":\"connected\",\"combine\":\"add\"}", 1),
                "\"count\"") == 4);
    exact(3, 4, 0);
    invoke(CLOSE, 1);

    fixture_case = 37;
    invoke(OPEN, 1);
    CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 6);
    CHECK(field(invoke(VIEW, 1), "\"count\"") == 6);
    exact(2, 6, 0);
    invoke(CLOSE, 1);
}

#undef AIM_AT
#undef PICK_AT
#undef LOOK_AT

static void synthetic(void)
{
    const sh_asset_local local = { fixture, NULL, NULL };
    sh_asset_source = &local;
    request.kind = SH_ASSET_BMODEL;
    request.name = "maps/test/_combo/_world.bmodel";
    for (fixture_case = 1; fixture_case <= 5; ++fixture_case) invoke(OPEN, 0);
    fixture_case = 0;
    CHECK(field(invoke(OPEN, 1), "\"triangles\"") == 3);
    invoke("{\"session\":8,\"op\":\"close\"}", 1);
    invoke("{\"session\":8,\"op\":\"view\"}", 0);
    invoke("{\"session\":7,\"op\":\"hit\",\"origin\":[1,2],\"dir\":[0,0,0]}", 0);
    const char *s = invoke(HIT, 1);
    CHECK(strstr(s, "\"material\":\"top\"") && strstr(s, "\"distance\":2,"));
    CHECK(strstr(s, "\"normal\":[0,0,1]") || strstr(s, "\"normal\":[-0,0,1]"));
    CHECK(strstr(invoke("{\"session\":7,\"op\":\"hit\"," EYE ",\"distance\":1}", 1), "\"hit\":false"));
    CHECK(field(invoke(VIEW, 1), "\"count\"") == 3);
    /* A full turn keeps nearby geometry. Only flight widens the side planes,
     * and geometry outside both the eye radius and the margin stays culled. */
    #define TURN "{\"session\":7,\"op\":\"view\",\"vp\":[1,0,0,0,0,1,0,0,0,0,1,0,"
    #define AWAY "4,0,0,1],\"origin\":[0,0,2]"
    #define FAR_FLIGHT ",0,0,1],\"origin\":[0,0,500],\"flight\":true}"
    CHECK(strstr(invoke(TURN AWAY "}", 1), "\"chunks\":[]"));
    CHECK(field(invoke(TURN AWAY ",\"flight\":true}", 1), "\"count\"") == 3);
    CHECK(field(invoke(TURN "1.2" FAR_FLIGHT, 1), "\"count\"") == 3);
    CHECK(strstr(invoke(TURN "1.3" FAR_FLIGHT, 1), "\"chunks\":[]"));
    #undef TURN
    #undef AWAY
    #undef FAR_FLIGHT
    s = invoke("{\"session\":7,\"op\":\"preview\"," EYE "}", 1);
    CHECK(field(s, "\"revision\"") == 1 && field(s, "\"vertices\"") == 6);
    CHECK(binary.n == 72 && strstr(s, "\"members\":[0,0,0,1]"));
    exact(1, 0, 0);
    CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 2);
    exact(2, 2, 0);
    exact(1, 0, 0);
    invoke("{\"session\":7,\"op\":\"chunk\",\"revision\":1,\"ids\":[0]}", 0);
    invoke("{\"session\":7,\"op\":\"chunk\",\"revision\":2,\"ids\":[2]}", 0);
    s = invoke("{\"session\":7,\"op\":\"chunk\",\"revision\":2,\"ids\":[0],\"isolate\":true}", 1);
    CHECK(strstr(s, "\"selected\":true") && field(s, "\"vertices\"") == 6);
    CHECK(binary.n == 6 * 24 + 6 * 4);
    if (binary.n == 168) {
        CHECK(((float *)binary.p)[18] == 1.25f && ((float *)binary.p)[19] == -2.5f);
        CHECK((unsigned char)binary.p[122] == 255);
        CHECK(((unsigned *)(binary.p + 144))[5] == 5);
    }
    CHECK(field(invoke(SELECT "\"connected\",\"refine\":true,\"combine\":\"remove\"}", 1), "\"count\"") == 0);
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == 2);
    CHECK(field(invoke(EDIT("redo"), 1), "\"count\"") == 0);
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == 2);
    CHECK(field(invoke(EDIT("hide"), 1), "\"hidden\"") == 2);
    CHECK(strstr(invoke(HIT, 1), "\"material\":\"base\""));
    CHECK(strstr(invoke("{\"session\":7,\"op\":\"hit\"," EYE ",\"isolate\":true}", 1), "\"material\":\"top\""));
    CHECK(field(invoke(EDIT("restore"), 1), "\"hidden\"") == 0);
    CHECK(field(invoke(EDIT("hideOthers"), 1), "\"hidden\"") == 1);
    invoke(EDIT("restore"), 1);
    for (int i = 0; i < 16; ++i) {
        CHECK(!field(invoke(EDIT("clear"), 1), "\"count\""));
        CHECK(field(invoke(SELECT "\"object\"}", 1), "\"count\"") == 2);
    }
    invoke(CLOSE, 1);
    invoke(HIT, 0);
    volatile long stop = 1;
    request.cancelled = &stop;
    invoke(OPEN, 0);
    request.cancelled = NULL;
    targeting();
    free_selection();
    rounded_seams();
    reindexed_faces();
    surface_junctions();
    curved_peaks();
    enclosed_inserts();
    automatic_repairs();
    levels();
    sh_asset_source = NULL;
}

static double now_ms(void)
{
    LARGE_INTEGER stamp, hz;
    QueryPerformanceCounter(&stamp); QueryPerformanceFrequency(&hz);
    return 1000.0 * (double)stamp.QuadPart / (double)hz.QuadPart;
}
#define CAB_RAY "\"origin\":[130,2880,-490],\"dir\":[0,1,0]"
#define CAB_SELECT "{\"session\":7,\"op\":\"select\"," CAB_RAY ",\"mode\":"
#define CAB_HIT "{\"session\":7,\"op\":\"hit\"," CAB_RAY "}"
#define CAB_VIEW "{\"session\":7,\"op\":\"view\",\"origin\":[130,2880,-490],\"budget\":400000,\"vp\":[0.001,0,0,0,0,0.001,0,0,0,0,0.001,0,0,-3,0,1]}"
static void report_memory(const char *label)
{
    PROCESS_MEMORY_COUNTERS_EX info = { 0 };
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&info, sizeof info)) {
        printf("%s private %.1f MiB, process peak commit %.1f MiB\n",
               label, info.PrivateUsage / 1048576.0, info.PeakPagefileUsage / 1048576.0);
    }
}
static void check_entry(const char *s)
{
    const char *pos = strstr(s, "\"floor\":[");
    float x, y, z;
    CHECK(pos && strstr(s, "\"forward\":"));
    if (!pos || sscanf_s(pos, "\"floor\":[%f,%f,%f]", &x, &y, &z) != 3) return;
    char shot[256];
    sprintf_s(shot, sizeof shot, "{\"session\":7,\"op\":\"hit\",\"origin\":[%.9g,%.9g,%.9g],\"dir\":[0,0,-1],\"distance\":12}",
              x, y, z + 6);
    const char *floor_hit = invoke(shot, 1);
    printf("floor: %s\n", floor_hit);
    CHECK(strstr(floor_hit, "\"hit\":true"));
    sprintf_s(shot, sizeof shot, "{\"session\":7,\"op\":\"hit\",\"origin\":[%.9g,%.9g,%.9g],\"dir\":[0,0,1],\"distance\":93}",
              x, y, z + 1);
    CHECK(strstr(invoke(shot, 1), "\"hit\":false"));
}

/* Reassemble the camera's ordered stream in bounded batches, just as the
 * WebView does. Each material range and vertex index must fit its own leaf. */
static void stream(unsigned revision, int isolate, const char *flight)
{
    char cmd[1024];
    strcpy_s(cmd, sizeof cmd, flight ? flight : CAB_VIEW);
    if (isolate) strcpy_s(cmd + strlen(cmd) - 1, 64, ",\"isolate\":true}");
    char *reply = _strdup(invoke(cmd, 1));
    char *p = reply;
    unsigned visited = 0, triangles = 0, materials = 0, cost[4] = {0}, submitted[4] = {0};
    size_t bytes = 0;
    double start = now_ms();
    while ((p = strstr(p, "{\"id\":")) != NULL) {
        unsigned count = 0, requested = 0, expected = 0;
        size_t at = (size_t)sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"revision\":%u,\"isolate\":%s,\"op\":\"chunk\",\"ids\":[",
                                     revision, isolate ? "true" : "false");
        while (p && requested < 24) {
            unsigned n = field(p, "\"count\"");
            if (requested && (expected + n) * 84 > 2u * 1024u * 1024u) break;
            unsigned level = field(p, "\"lod\"");
            CHECK(level < 4);
            if (level < 4) cost[level] += n;
            at += sprintf_s(cmd + at, sizeof cmd - at, "%s%u", requested ? "," : "", field(p, "\"id\""));
            expected += n;
            ++requested;
            p = strstr(p + 1, "{\"id\":");
        }
        strcpy_s(cmd + at, sizeof cmd - at, "]}");
        const char *s = invoke(cmd, 1);
        CHECK(binary.n && binary.n <= 2u * 1024u * 1024u);
        bytes += binary.n;
        for (const char *m = s; (m = strstr(m, "\"material\":")) != NULL; ++m) ++materials;
        while ((s = strstr(s, "{\"id\":")) != NULL) {
            unsigned offset = field(s, "\"offset\""), nv = field(s, "\"vertices\""), ni = field(s, "\"indices\"");
            size_t end = offset + (size_t)nv * 24 + (size_t)ni * 4;
            CHECK(ni && ni % 3 == 0 && nv && end <= binary.n);
            if (end <= binary.n) {
                const unsigned *indices = (const unsigned *)(binary.p + offset + nv * 24);
                for (unsigned i = 0; i < ni; ++i) CHECK(indices[i] < nv);
            }
            count += ni / 3;
            unsigned level = field(s, "\"id\"") >> 24;
            if (level < 4) submitted[level] += ni / 3;
            ++visited; ++s;
        }
        CHECK(flight ? count <= expected : count == expected);
        triangles += count;
        if (!p) break;
    }
    free(reply);
    CHECK(visited && materials >= visited);
    CHECK(cost[0] == submitted[0]);
    if (flight) {
        printf("lod exact %u mid %u -> %u distant %u -> %u\n",
               cost[0], cost[1], submitted[1], cost[2], submitted[2]);
        CHECK(cost[1] + cost[2] + cost[3] > submitted[1] + submitted[2] + submitted[3]);
    }
    if (flight && strstr(flight,"\"flight\":false")) {
        CHECK(bytes < 96u*1024u*1024u && cost[3] && submitted[3]);
        printf("orbit coverage %u leaves LOD3 %u triangles %zu bytes\n",visited,submitted[3],bytes);
    }
    CHECK(isolate ? triangles == 2622 : triangles > 0);
    printf("%s stream: %u chunks, %u surfaces, %u triangles, %zu bytes in %.2f ms\n",
           isolate ? "single" : flight ? "flight" : "local", visited, materials, triangles, bytes, now_ms() - start);
}
/* Move the reticle across one cabinet. Compare source draw/face membership,
 * since a different machine has the same material and triangle count. */
static void cabinet_hover_sweep(void)
{
    const char *baseline = invoke("{\"session\":7,\"op\":\"preview\"," CAB_RAY "}", 1);
    const char *members = strstr(baseline, "\"members\":[");
    CHECK(members);
    if (!members) return;
    char *groups[3] = {_strdup(members), NULL, NULL};
    unsigned ngroups = 1;
    unsigned hits = 0, same = 0, skipped = 0, wrong_size = 0;
    double hover_ms = 0;
    for (int x = 105; x <= 155; x += 5) for (int z = -570; z <= -450; z += 10) {
        char cmd[224];
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"hit\",\"origin\":[%d,2880,%d],\"dir\":[0,1,0]}", x, z);
        const char *s = invoke(cmd, 1);
        if (!strstr(s, "models/mapobjects/prop/arcademachine")) continue;
        ++hits;
        unsigned hit_draw = field(s, "\"draw\"");
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"origin\":[%d,2880,%d],\"dir\":[0,1,0]}", x, z);
        double start = now_ms();
        s = invoke(cmd, 1);
        hover_ms += now_ms() - start;
        if (!field(s, "\"vertices\"")) ++skipped;
        members = strstr(s, "\"members\":[");
        unsigned which = 0;
        if (!members) { CHECK(0); break; }
        while (which < ngroups && strcmp(members, groups[which])) ++which;
        if (which == ngroups && ngroups < 3) groups[ngroups++] = _strdup(members);
        CHECK(which < ngroups);
        int same_group = which == 0;
        if (same_group) ++same;
        if (field(s, "\"vertices\"") != 2622 * 3) ++wrong_size;
        // Rays through gaps hit machines farther back. Compare only the
        // front cabinet with its own reference set on this fixture.
        CHECK(same_group == (hit_draw == 2206));
    }
    printf("cabinet hover sweep: %u hits, %u front, %u unresolved, %u unexpected sizes, %.3f ms per preview\n",
           hits, same, skipped, wrong_size, hover_ms / (hits ? hits : 1));
    CHECK(same && hits > same && !skipped && !wrong_size);
    CHECK(ngroups == 3);
    // Check disjoint source IDs. Matching triangle totals alone can hide a
    // duplicated component balanced by another missing one.
    unsigned char *owners = (unsigned char *)calloc(3 * 65536, 1);
    CHECK(owners);
    for (unsigned i = 0; i < ngroups; ++i) {
        const char *p = strchr(groups[i], '[') + 1;
        for (unsigned j = 0; owners && j < 2622; ++j) {
            char *end;
            unsigned draw = strtoul(p, &end, 10);
            if (*end != ',') { CHECK(0); break; }
            unsigned face = strtoul(end + 1, &end, 10);
            unsigned slot = draw == 1715 ? 0 : draw == 1717 ? 1 : draw == 2206 ? 2 : 3;
            if (slot >= 3 || face >= 65536) { CHECK(0); break; }
            CHECK(!owners[slot * 65536 + face]);
            owners[slot * 65536 + face] = (unsigned char)(i + 1);
            if (*end != ',') { CHECK(*end == ']' && j == 2621); break; }
            p = end + 1;
        }
        free(groups[i]);
    }
    free(owners);
}

/* The old 739-face fallback cut across the housing, inset and rim. These
 * down-rays hit the same ring in two source draws and two independent finishes. */
static void tower_platform(void)
{
    static const struct { float x, y; const char *name; unsigned triangles; } points[] = {
        {13457.89f, 2393.82f, "textures/industrial/walls/panel_maint_1_steel", 544},
        {13482.70f, 2480.33f, "textures/industrial/walls/panel_maint_1_steel", 544},
        {13391.74f, 2163.11f, "textures/whitecollar/wc_greeble_d3_5", 306},
        {13366.93f, 2076.60f, "textures/whitecollar/greeble_panels_dark_grey", 122},
        {13481.37f, 2227.31f, "textures/industrial/floors/floor_rubber", 31},
        {13400.00f, 2191.95f, "textures/industrial/walls/panel_maint_1_steel", 214}
    };
    // In automatic mode the upright sides leave the ring and belong to
    // their housings. Refine deliberately follows the original finishes.
    static const unsigned automatic[] = {305,305,20,102,245,245};
    char cmd[480], ray[176], *ring = NULL;
    float inset[245 * 9] = {0};
    double cost[2] = {0};
    for (int mode = 0; mode < 2; ++mode) for (unsigned i = 0; i < _countof(points); ++i) {
        const char *kind = mode ? "connected" : "object";
        sprintf_s(ray, sizeof ray, "\"origin\":[%.2f,%.2f,-780],\"dir\":[0,0,-1]", points[i].x, points[i].y);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"%s\",%s}", kind, ray);
        double start = now_ms();
        const char *s = invoke(cmd, 1);
        cost[mode] += now_ms() - start;
        unsigned count = field(s, "\"count\""), rev = field(s, "\"revision\""), token = field(s, "\"token\"");
        // The rubber insert is bordered entirely by one steel surround.
        // Fine picking still splits them into the original 31 and 214 faces.
        int framed = !mode && i >= 4;
        CHECK(count == (mode ? points[i].triangles : automatic[i]) && binary.n == count * 36 && !strstr(s, "\"patch\""));
        if (framed && binary.n == sizeof inset) {
            if (i == 4) memcpy(inset, binary.p, sizeof inset);
            else CHECK(!memcmp(inset, binary.p, sizeof inset));
        }
        CHECK(strstr(s, points[i].name));
        if (i < 2 && binary.n == (mode ? 544 : automatic[i]) * 36) {
            if (!ring) { ring = malloc(binary.n); if (ring) memcpy(ring, binary.p, binary.n); }
            CHECK(ring && !memcmp(ring, binary.p, binary.n));
            if (i == 1) { free(ring); ring = NULL; }
        }
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"%s\",\"revision\":%u,"
                  "\"token\":%u,\"combine\":\"replace\",%s}", kind, rev, token, ray);
        s = invoke(cmd, 1);
        char material[200];
        sprintf_s(material, sizeof material, "\"materials\":[\"%s\"]", points[i].name);
        CHECK(field(s, "\"count\"") == count);
        if (framed) CHECK(strstr(s, points[4].name) && strstr(s, points[5].name));
        else CHECK(strstr(s, material));
        invoke(EDIT("clear"), 1);
    }
    free(ring);
    printf("platform: six uncached picks, object %.3f ms, connected %.3f ms mean\n",
           cost[0] / _countof(points), cost[1] / _countof(points));
}

/* The tread, steel frame and riser meet across independently rounded draws.
 * Test both repeated triangles and ordinary steps, invalidating the cache on each pick. */
static void tower_steps(void)
{
    static const struct { int start, end; unsigned faces; } steps[] = {
        {17,22,34}, {29,61,83}, {68,73,38}, {107,129,68}, {321,343,77}
    };
    char ray[240], cmd[512];
    double elapsed = 0, worst = 0;
    unsigned probes = 0;
    for (unsigned i = 0; i < _countof(steps); ++i) {
        size_t bytes = steps[i].faces * 36;
        float *reference = malloc(bytes);
        if (!reference) { CHECK(0); return; }
        int ready = 0;
        for (int angle = steps[i].start; angle <= steps[i].end; ++angle) {
            double rad = angle * 0.017453292519943295;
            float x = (float)sin(rad), y = (float)cos(rad);
            for (int side = 0; side < 3; ++side) {
                float rho = side == 2 ? 930 : side ? 886 : 855;
                sprintf_s(ray, sizeof ray, "\"origin\":[%.9g,%.9g,%d],\"dir\":[%.9g,%.9g,%d]",
                          13236 + x*rho, 1620 + y*rho, side == 2 ? -940 : -870,
                          side == 2 ? -x : 0, side == 2 ? -y : 0, side == 2 ? 0 : -1);
                sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s}", ray);
                double start = now_ms();
                const char *s = invoke(cmd, 1);
                double ms = now_ms() - start;
                elapsed += ms; if (ms > worst) worst = ms;
                ++probes;
                if (field(s, "\"count\"") != steps[i].faces || binary.n != bytes) {
                    fprintf(stderr, "angle %d side %d: %s\n", angle, side, s);
                    CHECK(0); continue;
                }
                if (!ready) { memcpy(reference, binary.p, bytes); ready = 1; }
                CHECK(!memcmp(reference, binary.p, bytes));
                sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"revision\":%u,"
                          "\"token\":%u,\"combine\":\"replace\",%s}", field(s, "\"revision\""), field(s, "\"token\""), ray);
                s = invoke(cmd, 1);
                CHECK(field(s, "\"count\"") == steps[i].faces);
                if (field(s, "\"count\"") == steps[i].faces) {
                    painted = reference;
                    exact(field(s, "\"revision\""), steps[i].faces, 2);
                    painted = NULL;
                }
                invoke(EDIT("clear"), 1);
            }
        }
        free(reference);
    }
    printf("tower steps: %u cold previews with click and output parity, mean %.3f ms, worst %.3f ms\n",
           probes, elapsed/probes, worst);
}

/* A fresh hit anywhere on the frame, a closed inset or its front band
 * must resolve to the same housing without capturing the adjacent step. */
static void tower_housing(void)
{
    static const int heights[] = {-958, -895, -886, -883, -877};
    static const unsigned refined[] = {311, 311, 20, 311, 16};
    char ray[240], cmd[512];
    float reference[430 * 9];
    int ready = 0;
    double elapsed = 0, worst = 0;
    unsigned probes = 0;
    for (int angle = 131; angle <= 161; angle += 2) {
        double rad = angle * 0.017453292519943295;
        float x = (float)sin(rad), y = (float)cos(rad);
        for (unsigned i = 0; i <= _countof(heights); ++i) {
            int band = i == _countof(heights);
            sprintf_s(ray, sizeof ray, "\"origin\":[%.9g,%.9g,%d],\"dir\":[%.9g,%.9g,0]",
                      13236 + x*980, 1620 + y*980, band ? -952 : heights[i], -x, -y);
            for (int manual = 0; manual <= (angle == 131); ++manual) {
                unsigned expected = manual ? (band ? 109 : refined[i]) : 430;
                const char *mode = manual ? "connected" : "object";
                sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"%s\",%s}", mode, ray);
                double start = now_ms();
                const char *s = invoke(cmd, 1);
                double ms = now_ms() - start;
                if (!manual) {
                    elapsed += ms; if (ms > worst) worst = ms;
                    ++probes;
                }
                if (field(s, "\"count\"") != expected || binary.n != expected * 36) {
                    fprintf(stderr, "housing %d at %d: %s\n", angle, band ? -952 : heights[i], s);
                    CHECK(0); continue;
                }
                if (!manual) {
                    if (!ready) { memcpy(reference, binary.p, sizeof reference); ready = 1; }
                    CHECK(!memcmp(reference, binary.p, sizeof reference));
                }
                sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"%s\",\"revision\":%u,"
                          "\"token\":%u,\"combine\":\"replace\",%s}", mode, field(s, "\"revision\""), field(s, "\"token\""), ray);
                s = invoke(cmd, 1);
                CHECK(field(s, "\"count\"") == expected);
                if (!manual && field(s, "\"count\"") == expected) {
                    CHECK(strstr(s, "wc_greeble_d3_5") && strstr(s, "ind_panels_steel") && strstr(s, "panel_maint_tall_1_gray") &&
                          strstr(s, "uac_light_white") && strstr(s, "panel_maint_1_steel"));
                    painted = reference;
                    exact(field(s, "\"revision\""), expected, 3);
                    painted = NULL;
                } else if (band) {
                    CHECK(strstr(s, "\"materials\":[\"textures/industrial/walls/panel_maint_tall_1_gray\"]"));
                }
                invoke(EDIT("clear"), 1);
            }
        }
    }
    // The front, its flush light, and both finishes of the upright must
    // resolve to the housing. Aim from the step and platform side as well.
    static const struct { double v[6]; unsigned count; } corners[] = {
        {{13757.482,892.262,-936.373,-.595703,.803205,0},430},
        {{13781.023,909.722,-917.333,-.595703,.803205,0},430},
        {{13910.637,1066.664,-938.133,-.634429,-.772981,0},430},
        {{13911.115,1101.122,-937.910,-.359555,.266664,-.894209},8},
        {{13894.970,1079.521,-915.500,-.634392,-.773011,0},430},
        {{13863.676,1105.203,-904.833,-.634387,-.773016,0},430},
        {{13847.184,1118.737,-904.833,-.634394,-.773010,0},430},
        {{13861.205,1139.374,-904.602,-.307596,.228126,-.923766},305}
    };
    CHECK(ready);
    for (unsigned i = 0; ready && i < _countof(corners); ++i) {
        const double *v = corners[i].v;
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\","
                  "\"origin\":[%.9g,%.9g,%.9g],\"dir\":[%.9g,%.9g,%.9g]}", v[0],v[1],v[2],v[3],v[4],v[5]);
        const char *s = invoke(cmd, 1);
        if (field(s, "\"count\"") != corners[i].count) printf("corner %u %s\n",i,s);
        CHECK(field(s, "\"count\"") == corners[i].count && binary.n == corners[i].count * 36);
        if (corners[i].count == 430) {
            CHECK(binary.n == sizeof reference && !memcmp(reference, binary.p, sizeof reference));
        } else {
            for (size_t j = 0; j + 36 <= binary.n; j += 36)
                for (unsigned k = 0; k < 430; ++k)
                    CHECK(memcmp(binary.p + j, reference + 9*k, 36));
        }
    }
    printf("tower housing: %u cold previews, mean %.3f ms, worst %.3f ms\n", probes, elapsed/probes, worst);
}

/* A frosted pane in Argent Tower has 36 faces twice, with different vertex
 * IDs and sometimes a different starting corner. Its frame is separate. */
static void tower_glass(void)
{
    static const int ys[] = {1566, 1588, 1632, 1654};
    static const int zs[] = {-1083, -1103, -1142, -1162, -1201, -1221};
    char cmd[512], ray[224];
    float reference[72 * 9];
    unsigned probes = 0;
    double elapsed = 0, worst = 0;
    for (unsigned i = 0; i < _countof(ys); ++i) for (unsigned j = 0; j < _countof(zs); ++j) {
        sprintf_s(ray, sizeof ray, "\"origin\":[14276,%d,%d],\"dir\":[-1,0,0]", ys[i], zs[j]);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s}", ray);
        double start = now_ms();
        const char *s = invoke(cmd, 1);
        double ms = now_ms() - start;
        elapsed += ms; if (ms > worst) worst = ms;
        if (field(s, "\"count\"") != 72 || binary.n != sizeof reference) {
            fprintf(stderr, "glass %d at %d: %s\n", ys[i], zs[j], s);
            CHECK(0); continue;
        }
        if (!probes++) memcpy(reference, binary.p, sizeof reference);
        CHECK(!memcmp(reference, binary.p, sizeof reference));
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"revision\":%u,"
                  "\"token\":%u,\"combine\":\"replace\",%s}", field(s, "\"revision\""), field(s, "\"token\""), ray);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == 72);
        if (field(s, "\"count\"") == 72) {
            painted = reference;
            exact(field(s, "\"revision\""), 72, 4);
            painted = NULL;
        }
        invoke(EDIT("clear"), 1);
    }
    CHECK(probes == _countof(ys) * _countof(zs));
    if (probes) printf("tower glass: %u cold previews, mean %.3f ms, worst %.3f ms\n", probes, elapsed/probes, worst);
}

/* Aim at the orange strip, both jaws and a hinge on each of the four tower
 * mechanisms. Alternating through four targets defeats the three-entry cache. */
static void source_picks(int tower)
{
    static const struct { double v[6]; unsigned count; } probes[] = {
        {{10709.34082,4333.377441,4665.001953,0.3230888546,0.7764609456,0.5410379171},12}, // 1617/549
        {{10718.17188,4329.279297,3476.236084,-0.5134493113,0.6314265132,-0.5810940266},12}, // 1617/561
        {{10707.82324,4332.213867,4755.00293,0.3324586749,0.7988812327,-0.5012584925},12}, // 1617/585
        {{10744.58887,4395.385742,3021.403809,0.2579805553,-0.8234643936,0.5053241253},12}, // 1618/1159
        {{10703.24805,4326.835449,3388.850098,0.3061970174,0.737005353,0.6025499701},12}, // 1618/1375
        {{10530.89746,-689.1818237,3031.304199,0.6425568461,-0.5813397765,0.4991641045},12}, // 2594/3589
        {{10589.87891,-735.1034546,4763.846191,-0.8115683198,0.3153270185,-0.4918595254},12}, // 2594/4021
        {{10588.76953,-725.2158203,4670.315918,-0.6736311913,-0.5089260936,0.5359246731},12}, // 2594/4225
        {{10594.4043,-726.5610352,3394.163574,-0.6377944946,-0.4842673838,0.598918438},12}, // 2594/4237
        {{10596.21582,-741.4308472,3481.547607,-0.7621904016,0.2956217229,-0.5759111047},12}, // 2594/4249
        {{9068.368164,3151.641357,-2742.652832,0.398473829,-0.2517594397,-0.8819500208},455}, // 19/3227
        {{-130.5368958,1961.359741,-718.6869507,0.6715430021,0.7037610412,0.2318413854},78}, // 2217/4629
        {{-309.7643433,1904.715698,-707.3036499,0.4100479186,0.392354846,0.8233579993},224}, // 2217/3105
        {{646.0055542,2607.475098,-1774.764771,-0.7626015544,0.599511385,0.2429503649},1015}, // 2243/5022
        {{1290.07666,-2405.204102,427.5641785,-0.3877569437,-0.6020661592,0.6979691982},393}, // 557/1020
        {{1304.010254,-2405.402832,431.2271423,0.0007013338036,-0.4360132217,0.8999399543},393}, // 557/1023
        {{1270.603271,-2395.581299,423.8622437,0.4620682299,-0.8861343861,-0.03547829017},393}, // 557/1049
        {{1023.19281,-2510.516846,175.650116,-0.2656394243,-0.8382432461,0.4762183726},239}, // 2386/1097
    };
    const char *format = "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\","
                         "\"origin\":[%.10g,%.10g,%.10g],\"dir\":[%.10g,%.10g,%.10g]}";
    for (unsigned i = 0; i < _countof(probes); ++i) {
        if ((probes[i].count == 12) != tower) continue;
        const double *v = probes[i].v;
        char cmd[400];
        sprintf_s(cmd, sizeof cmd, format, v[0],v[1],v[2],v[3],v[4],v[5]);
        const char *result = invoke(cmd, 1);
        CHECK(field(result, "\"count\"") == probes[i].count && binary.n == probes[i].count*36);
        if (!tower) continue;
        float triangles[12][9];
        if (binary.n != sizeof triangles) continue;
        memcpy(triangles, binary.p, sizeof triangles);
        for (unsigned j = 0; j < 12; ++j) {
            float *p = triangles[j], x[3], y[3], origin[3], dir[3];
            for (int k = 0; k < 3; ++k) { x[k] = p[k+3]-p[k]; y[k] = p[k+6]-p[k]; }
            for (int k = 0; k < 3; ++k)
                dir[k] = x[(k+1)%3]*y[(k+2)%3] - x[(k+2)%3]*y[(k+1)%3];
            double length = sqrt(dir[0]*dir[0]+dir[1]*dir[1]+dir[2]*dir[2]);
            for (int k = 0; k < 3; ++k) {
                dir[k] = (float)(dir[k]/length);
                origin[k] = (p[k] + p[k+3] + p[k+6])/3 - dir[k]*0.25f;
            }
            sprintf_s(cmd, sizeof cmd, format, origin[0],origin[1],origin[2],dir[0],dir[1],dir[2]);
            invoke(cmd, 1);
            CHECK(binary.n == sizeof triangles && !memcmp(binary.p, triangles, sizeof triangles));
        }
    }
}

static void orbit_stream(unsigned leaves)
{
    const char *view = "{\"session\":7,\"op\":\"view\",\"flight\":false,\"origin\":[150000,150000,150000],"
                       "\"focal\":600,\"vp\":[0.000005,0,0,0,0,0.000005,0,0,0,0,0.000005,0,0,0,0,1]}";
    const char *s = invoke(view, 1);
    CHECK(strstr(s,"\"complete\":true"));
    unsigned count = 0;
    for (const char *p = s; (p = strstr(p, "\"leaf\":")) != NULL; ++p) ++count;
    CHECK(count == leaves);
    stream(1, 0, view);
}

static void tower_picks(void)
{
    static const float rays[4][4][6] = {
        {{14874.988f,1467.011f,122.543f,-.327f,.938f,-.115f}, {14577.298f,1677.833f,-250.707f,-.708f,0,.706f},
         {14900.179f,1502.799f,100.707f,-.928f,.006f,.372f}, {14581.543f,1546.753f,-142.428f,0,-1,0}},
        {{13443.46f,2991.641f,-149.931f,-.971f,.026f,.237f}, {13293.831f,2961.298f,-250.707f,0,-.708f,.706f},
         {13353.2f,3284.179f,100.707f,-.006f,-.928f,.372f}, {13309.246f,2935.509f,-151.373f,1,0,0}},
        {{11696.957f,1808.779f,12.026f,.248f,-.969f,-.023f}, {11894.702f,1677.831f,-250.707f,.708f,0,.706f},
         {11571.822f,1737.201f,100.707f,.928f,-.006f,.372f}, {11920.491f,1693.246f,-151.373f,0,1,0}},
        {{13028.54f,248.36f,-149.931f,.971f,-.026f,.237f}, {13293.833f,278.702f,-250.707f,0,.708f,.706f},
         {13118.8f,-44.179f,100.707f,.006f,.928f,.372f}, {13162.754f,302.221f,-127.202f,-1,0,0}}
    };
    static const unsigned expected[] = {2472, 2548, 2602, 2468};
    request.name = "maps/game/sp/argent_tower/argent_tower/_combo/_world.bmodel";
    orbit_stream(field(invoke(OPEN, 1), "\"chunks\""));
    source_picks(1);
    double elapsed = 0, worst = 0;
    char cmd[512], ray[256], *sets[4] = {0};
    for (unsigned part = 0; part < 4; ++part) for (unsigned i = 0; i < 4; ++i) {
        const float *v = rays[i][part];
        sprintf_s(ray, sizeof ray, "\"origin\":[%.9g,%.9g,%.9g],\"dir\":[%.9g,%.9g,%.9g]",
                  v[0],v[1],v[2],v[3],v[4],v[5]);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",%s}", ray);
        double start = now_ms();
        const char *s = invoke(cmd, 1);
        double ms = now_ms() - start;
        elapsed += ms; if (ms > worst) worst = ms;
        if (!part) CHECK(strstr(s, "textures/industrial/walls/ind_panels_orange"));
        CHECK(field(s, "\"count\"") == expected[i] && field(s, "\"parts\"") == 11);
        CHECK(binary.n == 36 * expected[i]);
        const char *members = strstr(s, "\"members\":[");
        unsigned n;
        if (!members || !strchr(members, ']')) { CHECK(0); continue; }
        n = (unsigned)(strchr(members, ']') - members + 1);
        if (!part) sets[i] = sh_textn(members, n);
        CHECK(sets[i] && strlen(sets[i]) == n && !memcmp(members, sets[i], n));
    }
    for (unsigned i = 0; i < 4; ++i) free(sets[i]);
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s}", ray);
    const char *s = invoke(cmd, 1);
    unsigned token = field(s, "\"token\"");
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"revision\":1,\"token\":%u,%s}", token, ray);
    s = invoke(cmd, 1);
    CHECK(field(s, "\"count\"") == expected[3] && strstr(s, "panel_maint_1_green") && strstr(s, "ind_panels_steel"));
    // Combine two distant claws through the same painted IDs used by the viewer.
    const float *v = rays[0][0];
    sprintf_s(ray, sizeof ray, "\"origin\":[%.9g,%.9g,%.9g],\"dir\":[%.9g,%.9g,%.9g]",
              v[0],v[1],v[2],v[3],v[4],v[5]);
    for (int add = 1; add >= 0; --add) {
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s}", ray);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == expected[0]);
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"combine\":\"%s\","
                  "\"revision\":%u,\"token\":%u,%s}", add ? "add" : "remove", field(s, "\"revision\""),
                  field(s, "\"token\""), ray);
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == expected[3] + (add ? expected[0] : 0));
    }
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == expected[3] + expected[0]);
    CHECK(field(invoke(EDIT("redo"), 1), "\"count\"") == expected[3]);
    tower_platform();
    tower_steps();
    tower_housing();
    tower_glass();
    printf("tower: 16 uncached picks with source IDs, mean %.3f ms, worst %.3f ms\n", elapsed / 16, worst);
    invoke(CLOSE, 1);
}

// The world census found matching bevels on an open rim and on opposite
// sides of a slot. Neither should grow extra faces on a real object click.
static void open_rim(const char *ray, const char *material, unsigned expected)
{
    char cmd[320];
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",%s}", ray);
    const char *s = invoke(cmd, 1);
    CHECK(field(s, "\"count\"") == expected && strstr(s, material));
    s = invoke("{\"session\":7,\"op\":\"view\",\"isolate\":true,\"origin\":[0,0,0],"
               "\"vp\":[1e-7,0,0,0,0,1e-7,0,0,0,0,1e-7,0,0,0,0,1]}", 1);
    unsigned total = 0;
    while ((s = strstr(s, "{\"id\":")) != NULL) {
        total += field(s, "\"count\"");
        ++s;
    }
    CHECK(total == expected);
}

static void cliff_picks(void)
{
    const char *rays[] = {
        "\"origin\":[1290.07668,-2405.20414,427.56422],\"dir\":[-0.387757,-0.602066,0.697969]",
        "\"origin\":[1304.01016,-2405.40272,431.22712],\"dir\":[0.000701,-0.436013,0.899940]",
        "\"origin\":[1155.51681,-2347.51822,367.75296],\"dir\":[-0.687039,-0.549855,0.475012]",
        "\"origin\":[1101.57929,-2396.23007,322.17937],\"dir\":[-0.070412,-0.977834,0.197189]",
        "\"origin\":[1023.19279,-2510.51668,175.65011],\"dir\":[-0.265639,-0.838243,0.476218]"
    };
    unsigned token = 0;
    for (unsigned j = 0; j < _countof(rays); ++j) {
        char cmd[320];
        sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s,\"current\":%u}",
                  rays[j], token);
        const char *s = invoke(cmd, 1);
        if (!j) token = field(s, "\"token\"");
        if (j + 1 < _countof(rays)) {
            CHECK(field(s, "\"count\"") == 393 && field(s, "\"token\"") == token);
            CHECK(binary.n == (j ? 0 : 393*36));
        } else {
            // The adjacent slope is part of the same 4,475-face sheet.
            CHECK(field(s, "\"token\"") != token && field(s, "\"count\"") == 239);
        }
    }
    // A cached step must accept only the highlighted set at that scale.
    char cmd[320];
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s,\"scale\":1}", rays[0]);
    const char *hit = invoke(cmd, 1);
    unsigned count = field(hit, "\"count\"");
    CHECK(count > 393);
    sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",%s,\"scale\":1,"
              "\"revision\":%u,\"token\":%u}",rays[0],field(hit,"\"revision\""),field(hit,"\"token\""));
    double start = now_ms();
    CHECK(field(invoke(cmd,1),"\"count\"") == count);
    printf("cached ridge click %u faces %.3f ms\n", count, now_ms() - start);
    invoke(EDIT("clear"),1);
}

static void installed(const char *doom, int repeat)
{
    _snwprintf_s(game, MAX_PATH, _TRUNCATE, L"%hs", doom);
    const char *maps[] = { "bfg_division", "resource_ops", "blood_keep", "polar_core" };
    const unsigned counts[] = { 5527023, 6532640, 8032455, 7180626 };
    request.kind = SH_ASSET_BMODEL | SH_ASSET_FLAG_CAMPAIGN;
    report_memory("initial");
    tower_picks();
    for (unsigned pass = 0; pass < (repeat ? 13u : 4u); ++pass) {
        unsigned i = pass < 4 ? pass : 0;
        char name[256];
        sprintf_s(name, sizeof name, "maps/game/sp/%s/%s/_combo/_world.bmodel", maps[i], maps[i]);
        request.name = name;
        if (!pass) {
            sh_imgpreview_record rec;
            unsigned char *bytes = NULL;
            size_t length = 0;
            volatile long stop = 1;
            CHECK(sh_imgpreview_read_snapshot(request.kind, name, 1024, &rec, &bytes, &length, NULL)
                  == SH_IMGPREVIEW_READ_TOO_LARGE);
            CHECK(!rec.name && !rec.type && !bytes && length == 0);
            CHECK(sh_imgpreview_read_snapshot(request.kind, name, 512u << 20, &rec, &bytes, &length, &stop)
                  == SH_IMGPREVIEW_READ_FAILED);
            CHECK(!bytes && !length);
        }
        double start = now_ms();
        const char *s = invoke(OPEN, 1);
        printf("%s: %.1f ms %s\n", maps[i], now_ms() - start, s);
        CHECK(field(s, "\"triangles\"") == counts[i]);
        report_memory("opened");
        if (s[0]) {
            char flight[420];
            const char *floor_pos = strstr(s, "\"floor\":[");
            float x, y, z;
            if (floor_pos && sscanf_s(floor_pos, "\"floor\":[%f,%f,%f]", &x, &y, &z) == 3) {
                z += 83;
                sprintf_s(flight, sizeof flight, "{\"session\":7,\"op\":\"view\",\"flight\":true,"
                          "\"origin\":[%.9g,%.9g,%.9g],\"budget\":400000,\"focal\":600,"
                          "\"vp\":[1,0,0,0,0,0,1,1,0,1,0,0,%.9g,%.9g,%.9g,%.9g]}", x,y,z,-x,-z,-y-2,-y);
            } else { CHECK(0); break; }
            unsigned leaves = field(s, "\"chunks\"");
            check_entry(s);
            if (pass < 4) orbit_stream(leaves);
            if (pass < 4) stream(1, 0, flight);
        }
        if (!i) {
            if (!pass) cabinet_hover_sweep();
            if (!pass) source_picks(0);
            s = invoke(CAB_HIT, 1);
            printf("aim %s\n", s);
            CHECK(strstr(s, "models/mapobjects/prop/arcademachine"));
            start = now_ms();
            for (int rep = 0; rep < 100; ++rep) invoke(CAB_HIT, 1);
            printf("aim average %.3f ms\n", (now_ms() - start) / 100);
            start = now_ms();
            for (int rep = 0; rep < 20; ++rep) invoke(CAB_VIEW, 1);
            printf("view average %.3f ms\n", (now_ms() - start) / 20);
            start = now_ms();
            s = invoke("{\"session\":7,\"op\":\"preview\"," CAB_RAY "}", 1);
            printf("hover %.3f ms, %zu bytes\n", now_ms() - start, binary.n);
            CHECK(field(s, "\"vertices\"") == 7866 && binary.n == 7866 * 12);
            CHECK(field(s, "\"revision\"") == 1);
            exact(1, 0, 1);
            unsigned token = field(s, "\"token\"");
            char cmd[256];
            float *copy = (float *)malloc(binary.n);
            CHECK(copy && binary.n == 7866 * 12);
            if (!copy || binary.n != 7866 * 12) { free(copy); break; }
            memcpy(copy, binary.p, binary.n);
            sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\"," CAB_RAY
                      ",\"mode\":\"object\",\"current\":%u}", token);
            start = now_ms();
            for (unsigned h = 0; h < 100; ++h)
                CHECK(field(invoke(cmd, 1), "\"token\"") == token && binary.n == 0);
            printf("cabinet cached hover %.3f ms\n", (now_ms() - start) / 100);
            sprintf_s(cmd, sizeof cmd, CAB_SELECT "\"object\",\"revision\":1,\"token\":%u}", token);
            start = now_ms();
            s = invoke(cmd, 1);
            printf("object %.3f ms %s\n", now_ms() - start, s);
            unsigned revision = field(s, "\"revision\"");
            CHECK(field(s, "\"count\"") == 2622);
            CHECK(field(s, "\"parts\"") == 13);
            painted = copy;
            if (field(s, "\"count\"") == 2622) exact(revision, 2622, 1);
            painted = NULL;
            free(copy);
            stream(revision, 1, NULL);
            stream(revision, 0, NULL);
            CHECK(field(invoke(CAB_SELECT "\"connected\"}", 1), "\"count\"") == 1944);
            // Eight seats have different missing wedges. Aim on both sides
            // of the first bevel, then at the other seven instances.
            const char *rays[] = {
                "\"origin\":[845.7041,5398.477,784.9036],\"dir\":[0.46293,0.88609,0.02324]",
                "\"origin\":[858.322,5391.998,785.9249],\"dir\":[0.38568,0.73623,-0.55607]",
                "\"origin\":[858.4362,5392.218,786.1874],\"dir\":[0.26305,0.50062,-0.82473]",
                "\"origin\":[859.8742,5242.715,784.9036],\"dir\":[0.36578,-0.93041,0.02309]",
                "\"origin\":[536.255,4783.687,785.9247],\"dir\":[0.3161,0.76855,-0.55625]",
                "\"origin\":[519.7653,4556.833,784.9044],\"dir\":[0.59747,-0.80156,0.02299]",
                "\"origin\":[386.3762,4782,784.9036],\"dir\":[-0.53862,0.84223,0.02304]",
                "\"origin\":[392.7517,4556.675,784.9036],\"dir\":[-0.239,-0.97074,0.02318]",
                "\"origin\":[743.4189,3562.489,784.9043],\"dir\":[0.26986,0.96262,0.02309]",
                "\"origin\":[654.4242,3561.161,784.9044],\"dir\":[-0.4061,0.91354,0.02307]"
            };
            const unsigned originals[] = {109,109,109,111,109,109,109,111,109,107};
            for (unsigned j = 0; j < _countof(rays); ++j) {
                sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",%s}", rays[j]);
                s = invoke(cmd, 1);
                CHECK(field(s, "\"count\"") == originals[j]);
                exact(field(s, "\"revision\""), 127, 5);
                check_cushion_rim();
                sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s}", rays[j]);
                s = invoke(cmd, 1);
                CHECK(strstr(s, "\"recolor\":true") && !binary.n);
            }
            // With a second cushion selected the other one must stay blue.
            sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"select\",\"mode\":\"object\",\"combine\":\"add\",%s}", rays[0]);
            CHECK(field(invoke(cmd, 1), "\"count\"") == 216);
            sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"op\":\"preview\",\"mode\":\"object\",%s}", rays[0]);
            s = invoke(cmd, 1);
            CHECK(!strstr(s, "\"recolor\"") && field(s, "\"repairs\"") == 18 && binary.n == 127*36);
            open_rim("\"origin\":[8688.812,-8883.53,-1260.842],\"dir\":[-0.3192101,-0.9476838,0.0006395791]",
                     "models/mapobjects/prop/lab/med_stand", 109);
            invoke(EDIT("clear"), 1);
            cliff_picks();
        } else if (i == 1) {
            open_rim("\"origin\":[5469.536,424.2659,-87.6143],\"dir\":[0.7728332,-0.3831775,0.5058694]",
                     "models/mapobjects/prop/noodles_open", 407);
        }
        invoke(CLOSE, 1);
        report_memory("closed");
    }
    sh_imgpreview_shutdown();
    report_memory("after index release");
}
int main(int argc, char **argv)
{
    synthetic();
    for (int i = 1; i < argc; ++i)
        if (!strncmp(argv[i], "doom=", 5)) installed(argv[i] + 5, argc > 2 && !strcmp(argv[2], "repeat"));
    sh_explorer_shutdown();
    free(binary.p);
    printf("Asset Explorer scene: %d failures\n", failures);
    return failures ? 1 : 0;
}
