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
    unsigned char *data = (unsigned char *)calloc(1, 2048);
    *bytes = data;
    data[0] = 0x1b; memcpy(data + 1, "LMB", 3); put_u32(data + 8, 1);
    unsigned char *p = data + 12;
    *p = 4; memcpy(p + 4, "mega", 4); p += 8;
    put_u32(p + 12, 2); p += 16;
    *p = 3; memcpy(p + 4, "top", 3); p += 7;
    *p = 4; memcpy(p + 4, "base", 4); p += 8;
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
static int check_face(void *ctx, const char *mat, const unsigned char *a, const unsigned char *b,
                      const unsigned char *c, unsigned uv)
{
    CHECK(uv == 32);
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
#define BOX "{\"session\":7,\"op\":\"select\"," EYE ",\"mode\":\"box\",\"mins\":[0,0,-2],\"maxs\":[2,2,1],\"yaw\":90"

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
    CHECK(field(invoke(SELECT "\"face\",\"combine\":\"remove\"}", 1), "\"count\"") == 1);
    CHECK(field(invoke(EDIT("undo"), 1), "\"count\"") == 2);
    CHECK(field(invoke(EDIT("redo"), 1), "\"count\"") == 1);
    CHECK(field(invoke(SELECT "\"face\",\"combine\":\"add\"}", 1), "\"count\"") == 2);
    CHECK(field(invoke(EDIT("hide"), 1), "\"hidden\"") == 2);
    CHECK(strstr(invoke(HIT, 1), "\"material\":\"base\""));
    CHECK(strstr(invoke("{\"session\":7,\"op\":\"hit\"," EYE ",\"isolate\":true}", 1), "\"material\":\"top\""));
    CHECK(field(invoke(EDIT("restore"), 1), "\"hidden\"") == 0);
    CHECK(field(invoke(EDIT("hideOthers"), 1), "\"hidden\"") == 1);
    invoke(EDIT("restore"), 1);
    CHECK(field(invoke(BOX ",\"through\":true}", 1), "\"count\"") == 3);
    CHECK(field(invoke(BOX ",\"through\":false}", 1), "\"count\"") == 2);
    for (int i = 0; i < 16; ++i) {
        CHECK(!field(invoke(EDIT("clear"), 1), "\"count\""));
        CHECK(field(invoke(SELECT "\"surface\"}", 1), "\"count\"") == 2);
    }
    invoke(CLOSE, 1);
    invoke(HIT, 0);
    volatile long stop = 1;
    request.cancelled = &stop;
    invoke(OPEN, 0);
    request.cancelled = NULL;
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
static void stream(unsigned revision, int isolate)
{
    char cmd[1024];
    strcpy_s(cmd, sizeof cmd, CAB_VIEW);
    if (isolate) strcpy_s(cmd + strlen(cmd) - 1, 64, ",\"isolate\":true}");
    char *reply = _strdup(invoke(cmd, 1));
    char *p = reply;
    unsigned visited = 0, triangles = 0, materials = 0;
    size_t bytes = 0;
    double start = now_ms();
    while ((p = strstr(p, "{\"id\":")) != NULL) {
        unsigned count = 0, requested = 0, expected = 0;
        size_t at = (size_t)sprintf_s(cmd, sizeof cmd, "{\"session\":7,\"revision\":%u,\"isolate\":%s,\"op\":\"chunk\",\"ids\":[",
                                     revision, isolate ? "true" : "false");
        while (p && requested < 24) {
            unsigned n = field(p, "\"count\"");
            if (requested && (expected + n) * 84 > 2u * 1024u * 1024u) break;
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
            ++visited; ++s;
        }
        CHECK(count == expected);
        triangles += count;
        if (!p) break;
    }
    free(reply);
    CHECK(visited && materials >= visited);
    CHECK(isolate ? triangles == 2622 : triangles <= 400000);
    printf("%s stream: %u chunks, %u surfaces, %u triangles, %zu bytes in %.2f ms\n",
           isolate ? "single" : "local", visited, materials, triangles, bytes, now_ms() - start);
}
static void installed(const char *doom, int repeat)
{
    _snwprintf_s(game, MAX_PATH, _TRUNCATE, L"%hs", doom);
    const char *maps[] = { "bfg_division", "resource_ops", "blood_keep", "polar_core" };
    const unsigned counts[] = { 5527023, 6532640, 8032455, 7180626 };
    request.kind = SH_ASSET_BMODEL | SH_ASSET_FLAG_CAMPAIGN;
    report_memory("initial");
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
        if (s[0]) check_entry(s);
        if (!i) {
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
            start = now_ms();
            s = invoke(CAB_SELECT "\"object\"}", 1);
            printf("object %.3f ms %s\n", now_ms() - start, s);
            unsigned revision = field(s, "\"revision\"");
            CHECK(field(s, "\"count\"") == 2622);
            CHECK(field(s, "\"parts\"") == 13);
            if (field(s, "\"count\"") == 2622) exact(revision, 2622, 1);
            stream(revision, 1);
            stream(revision, 0);
            CHECK(field(invoke(CAB_SELECT "\"connected\"}", 1), "\"count\"") == 1944);
            CHECK(field(invoke(CAB_SELECT "\"material\"}", 1), "\"count\"") == 7866);
            s = invoke(CAB_SELECT "\"material\",\"mins\":[98,2894,-577],\"maxs\":[163,2951,-445]}", 1);
            CHECK(field(s, "\"count\"") == 2622);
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
