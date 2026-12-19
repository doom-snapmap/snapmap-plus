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
    unsigned char *data = (unsigned char *)calloc(1, 8192);
    *bytes = data;
    data[0] = 0x1b; memcpy(data + 1, "LMB", 3); put_u32(data + 8, 1);
    unsigned char *p = data + 12;
    *p = 4; memcpy(p + 4, "mega", 4); p += 8;
    put_u32(p + 12, 2); p += 16;
    *p = 3; memcpy(p + 4, "top", 3); p += 7;
    *p = 4; memcpy(p + 4, "base", 4); p += 8;
    if (fixture_case == 7) {
        /* A two-finish panel, two nearby details and a floor between the eye and panel. */
        static const float slabs[][4] = {{-30,-30,60,0}, {46,0,4,0}, {68,0,4,0}, {-40,-40,80,12}};
        put_u32(p, 24); put_u32(p + 4, 24); p += 52;
        for (int i = 0; i < 24; ++i) {
            const float *slab = slabs[i / 6];
            const int corners[] = {0,2,1,2,3,1};
            int v = corners[i % 6];
            put_f32(p, slab[0] + (v & 1) * slab[2]);
            put_f32(p + 4, slab[1] + (v >> 1) * slab[2]);
            put_f32(p + 8, slab[3]);
            p[41] = i >= 3;
            p += 48;
        }
        for (int i = 0; i < 24; ++i) { p[1] = (unsigned char)i; p += 2; }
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
static int check_face(void *ctx, const char *mat, const unsigned char *a, const unsigned char *b,
                      const unsigned char *c, unsigned uv)
{
    CHECK(uv == 32);
    if (painted) {
        const unsigned char *corners[] = {a, b, c};
        for (unsigned k = 0; k < 3; ++k) for (unsigned axis = 0; axis < 3; ++axis)
            CHECK(number_at(corners[k] + axis * 4) == painted[visits * 9 + k * 3 + axis]);
    }
    if (ctx) {
        CHECK(!strcmp(mat, "models/mapobjects/prop/arcademachine"));
        CHECK(number_at(a + 4) < 2953.6626f && number_at(b + 4) < 2953.6626f && number_at(c + 4) < 2953.6626f);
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
    int ok = sh_explorer_faces(&request, check_face, installed ? &obj : NULL, why, sizeof why);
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
    CHECK(field(invoke(SELECT "\"connected\"}", 1), "\"count\"") == 128);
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
                  ",\"mode\":\"connected\",\"current\":1,\"includeWorld\":%s}", i & 1 ? "true" : "false");
        s = invoke(cmd, 1);
        CHECK(field(s, "\"count\"") == 2);
    }
    s = invoke(SELECT "\"object\",\"revision\":1,\"token\":1}", 1);
    CHECK(field(s, "\"count\"") == 2);
    exact(2, 2, 0);
    invoke(SELECT "\"object\",\"revision\":2,\"token\":1}", 0);
    invoke(CLOSE, 1);
}

static void nearby_refinement(void)
{
    fixture_case = 7;
    invoke(OPEN, 1);
#define LOOK_AT(point) "\"origin\":[" point "],\"dir\":[0,0,-1]"
#define AIM_AT(point) "{\"session\":7,\"op\":\"preview\"," LOOK_AT(point)
#define PICK_AT(point) "{\"session\":7,\"op\":\"select\"," LOOK_AT(point)
#define REFINE ",\"mode\":\"connected\",\"refine\":true"
    const char *s = invoke(AIM_AT("0,1,20") ",\"mode\":\"object\"}", 1);
    CHECK(strstr(s, "\"blocked\":\"world\"") && strstr(s, "\"hit\":false") && !binary.n);
    CHECK(strstr(invoke(AIM_AT("0,1,5") REFINE "}", 1), "\"blocked\":\"anchor\""));
    s = invoke(AIM_AT("-10,-10,5") "}", 1);
    CHECK(field(s, "\"count\"") == 2 && field(s, "\"parts\"") == 1);
    s = invoke(PICK_AT("10,10,5") ",\"mode\":\"object\"}", 1);
    CHECK(field(s, "\"count\"") == 2 && strstr(s, "\"top\"") && strstr(s, "\"base\""));
    invoke(PICK_AT("47,1,5") ",\"mode\":\"object\",\"combine\":\"add\"}", 0);
    s = invoke(PICK_AT("47,1,5") REFINE ",\"combine\":\"add\"}", 1);
    CHECK(field(s, "\"count\"") == 4);
    // The next detail is close to the added piece, outside the original anchor.
    CHECK(strstr(invoke(AIM_AT("69,1,5") REFINE "}", 1), "\"blocked\":\"distant\""));
    CHECK(field(invoke(PICK_AT("69,1,5") REFINE ",\"combine\":\"add\"}", 1), "\"count\"") == 4);
    CHECK(strstr(invoke(AIM_AT("0,1,20") REFINE "}", 1), "\"blocked\":\"world\""));
    s = invoke(AIM_AT("0,1,20") REFINE ",\"includeWorld\":true}", 1);
    CHECK(field(s, "\"count\"") == 2);
    char cmd[384];
    sprintf_s(cmd, sizeof cmd, PICK_AT("0,1,20") REFINE ",\"token\":%u,\"combine\":\"add\"}", field(s, "\"token\""));
    invoke(cmd, 0);
    s = invoke(PICK_AT("0,1,20") REFINE ",\"includeWorld\":true,\"combine\":\"add\"}", 1);
    CHECK(field(s, "\"count\"") == 6);
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == 4);
    CHECK(field(invoke(EDIT("redo"), 1), "\"count\"") == 6);
    CHECK(field(invoke(PICK_AT("69,1,5") ",\"mode\":\"object\"}", 1), "\"count\"") == 2);
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == 6);
    CHECK(strstr(invoke(AIM_AT("69,1,5") REFINE "}", 1), "\"blocked\":\"distant\""));
    invoke(CLOSE, 1);
#undef REFINE
#undef AIM_AT
#undef PICK_AT
#undef LOOK_AT
}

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
    nearby_refinement();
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
    unsigned visited = 0, triangles = 0, materials = 0, cost[3] = {0}, submitted[3] = {0};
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
            CHECK(level < 3);
            if (level < 3) cost[level] += n;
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
            if (level < 3) submitted[level] += ni / 3;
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
        CHECK(cost[1] + cost[2] > submitted[1] + submitted[2]);
    }
    CHECK(isolate ? triangles == 2622 : triangles <= 400000);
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

/* Aim at the orange strip, both jaws and a hinge on each of the four tower
 * mechanisms. Alternating through four targets defeats the three-entry cache. */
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
    invoke(OPEN, 1);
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
    printf("tower: 16 uncached picks with source IDs, mean %.3f ms, worst %.3f ms\n", elapsed / 16, worst);
    invoke(CLOSE, 1);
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
            check_entry(s);
            if (pass < 4) stream(1, 0, flight);
        }
        if (!i) {
            if (!pass) cabinet_hover_sweep();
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
