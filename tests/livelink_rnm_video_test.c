/* livelink_rnm_video_test.c -- offline verification for:
 *   1. \\.\pipe\snapmap-plus-livelink.<pid> overlapped named-pipe EndFrame hot-reload server
 *   2. Dual-renderer Bink2 videoMap mod-serving detour and atomic <cache>\video\<sha256>.bk2/.bik materializer
 *   3. Backward-compatible 3-basis directional RNM in world_irradiance.inc (HLSL .decl, GLSL, and SPIR-V) */
#define WIN32_LEAN_AND_MEAN
#include "heap_out.h"
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "text.h"
#include "livelink.h"
#include "modvideo.h"
#include "mp_json.h"
#include "sha256.h"
#include "modprog.h"
#include "modbundle.h"
#include "modstock.h"

static int g_failed = 0, g_checks = 0;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

void backend_log(const char *message) { (void)message; }

/* =========================================================================
 * 1. Live-Link Pipe Server & EndFrame Batch Queue Test (< 20 ms offline)
 * ========================================================================= */

typedef struct test_drain_state {
    volatile LONG       stop_pump;
    volatile LONG       calls;
    DWORD               pump_tid;
    DWORD               last_drain_tid;
    sh_livelink_request last_req;
    int                 fail_next;
} test_drain_state;

static int test_drain_cb(const sh_livelink_request *req, void *ctx, char *err_out, size_t err_cap)
{
    test_drain_state *st = (test_drain_state *)ctx;
    st->last_drain_tid = GetCurrentThreadId();
    st->last_req = *req;
    InterlockedIncrement(&st->calls);
    if (st->fail_next) {
        st->fail_next = 0;
        strncpy_s(err_out, err_cap, "simulated EndFrame fault", _TRUNCATE);
        return 0;
    }
    return 1;
}

static DWORD WINAPI test_endframe_pump(LPVOID param)
{
    test_drain_state *st = (test_drain_state *)param;
    st->pump_tid = GetCurrentThreadId();
    while (!InterlockedCompareExchange(&st->stop_pump, 0, 0)) {
        sh_livelink_end_frame();
        SwitchToThread();
    }
    return 0;
}

static int pipe_send_recv(HANDLE h, const char *req_line, char *resp_out, size_t resp_cap)
{
    size_t n = strlen(req_line);
    DWORD wr = 0, total = 0;
    if (!WriteFile(h, req_line, (DWORD)n, &wr, NULL) || wr != (DWORD)n) return 0;
    while (total + 1 < (DWORD)resp_cap) {
        DWORD got = 0;
        if (!ReadFile(h, resp_out + total, 1, &got, NULL) || got == 0) break;
        total += got;
        if (resp_out[total - 1] == '\n') break;
    }
    resp_out[total] = '\0';
    return total > 0 && resp_out[total - 1] == '\n';
}

static void test_livelink_pipe(void)
{
    wchar_t pipe_name[128];
    test_drain_state st;
    HANDLE pump_thread = NULL, client = INVALID_HANDLE_VALUE;
    LARGE_INTEGER freq, t0, t1;
    char resp[512];
    mpj *doc;

    memset(&st, 0, sizeof st);
    _snwprintf_s(pipe_name, sizeof pipe_name / sizeof pipe_name[0], _TRUNCATE,
                 L"\\\\.\\pipe\\snapmap-plus-livelink-test.%lu", (unsigned long)GetCurrentProcessId());

    CHECK(sh_livelink_start_custom(pipe_name, "vk", 2000, test_drain_cb, &st) == 1);
    CHECK(sh_livelink_running() == 1);
    CHECK(wcscmp(sh_livelink_pipe_name(), pipe_name) == 0);

    pump_thread = CreateThread(NULL, 0, test_endframe_pump, &st, 0, NULL);
    CHECK(pump_thread != NULL);

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    client = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(client != INVALID_HANDLE_VALUE);

    /* 1. Ping */
    CHECK(pipe_send_recv(client, "{\"op\":\"ping\"}\n", resp, sizeof resp) == 1);
    doc = mpj_parse_decoded(resp, strlen(resp) - 1, 8);
    CHECK(doc && doc->type == MPJ_OBJ);
    if (doc) {
        mpj *ok = mpj_get(doc, "ok"), *pid = mpj_get(doc, "pid"),
            *el = mpj_get(doc, "elapsed_ms"), *ren = mpj_get(doc, "renderer");
        CHECK(ok && ok->type == MPJ_BOOL && ok->b == 1);
        CHECK(pid && mpj_int(pid) == (long long)GetCurrentProcessId());
        CHECK(el && mpj_is_num(el) && mpj_num(el) == 0.0);
        CHECK(ren && mpj_str_is(ren, "vk"));
        mpj_free(doc);
    }
    CHECK(InterlockedCompareExchange(&st.calls, 0, 0) == 0);

    /* 2. Reload with explicit modDir, preserveState, and domains */
    CHECK(pipe_send_recv(
        client,
        "{\"op\":\"reload\",\"modDir\":\"C:\\\\mods\\\\hell_keep\",\"preserveState\":true,\"domains\":[\"decls\",\"vt\",\"sound\",\"scripts\"]}\n",
        resp, sizeof resp) == 1);
    doc = mpj_parse_decoded(resp, strlen(resp) - 1, 8);
    CHECK(doc && doc->type == MPJ_OBJ);
    if (doc) {
        mpj *ok = mpj_get(doc, "ok"), *pid = mpj_get(doc, "pid"),
            *el = mpj_get(doc, "elapsed_ms"), *ren = mpj_get(doc, "renderer");
        CHECK(ok && ok->type == MPJ_BOOL && ok->b == 1);
        CHECK(pid && mpj_int(pid) == (long long)GetCurrentProcessId());
        CHECK(el && mpj_is_num(el) && mpj_num(el) >= 0.0 && mpj_num(el) < 20.0);
        CHECK(ren && mpj_str_is(ren, "vk"));
        mpj_free(doc);
    }
    CHECK(InterlockedCompareExchange(&st.calls, 0, 0) == 1);
    CHECK(st.last_drain_tid == st.pump_tid && st.last_drain_tid != GetCurrentThreadId());
    CHECK(!strcmp(st.last_req.mod_dir, "C:\\mods\\hell_keep"));
    CHECK(st.last_req.preserve_state == 1);
    CHECK(st.last_req.domains == (SH_LIVELINK_DOM_DECLS | SH_LIVELINK_DOM_VT | SH_LIVELINK_DOM_SOUND | SH_LIVELINK_DOM_SCRIPTS));

    /* 3. Reload with preserveState:false and default domains */
    CHECK(pipe_send_recv(client, "{\"op\":\"reload\",\"preserveState\":false}\n", resp, sizeof resp) == 1);
    CHECK(InterlockedCompareExchange(&st.calls, 0, 0) == 2);
    CHECK(st.last_req.preserve_state == 0);
    CHECK(st.last_req.domains == SH_LIVELINK_DOM_ALL);

    /* 4. Malformed JSON and unsupported op keep the pipe alive for subsequent valid calls */
    CHECK(pipe_send_recv(client, "{bad json\n", resp, sizeof resp) == 1);
    doc = mpj_parse_decoded(resp, strlen(resp) - 1, 8);
    CHECK(doc && mpj_get(doc, "ok") && mpj_get(doc, "ok")->b == 0);
    mpj_free(doc);

    CHECK(pipe_send_recv(client, "{\"op\":\"unknown\"}\n", resp, sizeof resp) == 1);
    doc = mpj_parse_decoded(resp, strlen(resp) - 1, 8);
    CHECK(doc && mpj_get(doc, "ok") && mpj_get(doc, "ok")->b == 0);
    mpj_free(doc);

    CloseHandle(client);

    /* 5. Reconnect a second client and verify server recycles instantaneously */
    {
        int tries = 0;
        do {
            client = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (client == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(pipe_name, 50);
            else if (client == INVALID_HANDLE_VALUE) SwitchToThread();
        } while (client == INVALID_HANDLE_VALUE && ++tries < 50);
    }
    CHECK(client != INVALID_HANDLE_VALUE);
    if (client != INVALID_HANDLE_VALUE) {
        CHECK(pipe_send_recv(client, "{\"op\":\"ping\"}\n", resp, sizeof resp) == 1);
        CloseHandle(client);
    }

    QueryPerformanceCounter(&t1);
    {
        double total_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
        CHECK(total_ms < 20.0);
    }

    InterlockedExchange(&st.stop_pump, 1);
    WaitForSingleObject(pump_thread, 2000);
    CloseHandle(pump_thread);
    sh_livelink_shutdown();
    CHECK(sh_livelink_running() == 0);
}

/* =========================================================================
 * 2. Bink2 videoMap Mod-Serving Detour & Atomic Cache Materialization Test
 * ========================================================================= */

static const unsigned char FAKE_BK2[] = "KB2j\x00\x01\x02\x03SNAPMAP_PLUS_CUSTOM_WORLD_MONITOR_STREAM";
static const unsigned char FAKE_BIK[] = "BIKi\x10\x20\x30\x40SNAPMAP_PLUS_CUSTOM_HUD_CINEMATIC";

static int mock_video_reader(const char *request, unsigned char **bytes, size_t *len)
{
    const unsigned char *src = NULL;
    size_t sz = 0;
    if (!_stricmp(request, "mods/k8monitr/screens/reactor.bk2")) {
        src = FAKE_BK2;
        sz = sizeof FAKE_BK2 - 1;
    } else if (!_stricmp(request, "video/mods/k8monitr/hud_intro.bik")) {
        src = FAKE_BIK;
        sz = sizeof FAKE_BIK - 1;
    }
    if (!src) return 0;
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, sz);
    if (!*bytes) return -1;
    memcpy(*bytes, src, sz);
    *len = sz;
    return 1;
}

static char g_observed_bink_path[512];
static uint8_t mock_bink_init(void *cinematic)
{
    const char *p = *(const char **)((unsigned char *)cinematic + SH_CINEMATIC_FILENAME_DATA_OFF);
    strncpy_s(g_observed_bink_path, sizeof g_observed_bink_path, p ? p : "", _TRUNCATE);
    return 1;
}

static void test_modvideo_detour(void)
{
    wchar_t tmp_base[MAX_PATH], cache_dir[MAX_PATH];
    unsigned char fake_cin[0xa8];
    const char *mod_bik_defaulted = "mods/k8monitr/screens/reactor.bik"; /* InitFromFile appends .bik */
    const char *mod_hud = "mods/k8monitr/hud_intro";
    const char *stock_vid = "video/boot_sequence.bik";
    const char *traversal = "mods/k8monitr/../../outside.bk2";
    sh_sha256 sha;
    char expected_hex[65];

    CHECK(GetTempPathW(MAX_PATH, tmp_base) > 0);
    _snwprintf_s(cache_dir, MAX_PATH, _TRUNCATE, L"%ssp_vid_%lu", tmp_base, (unsigned long)GetCurrentProcessId());
    CreateDirectoryW(cache_dir, NULL);

    CHECK(sh_modvideo_set_cache_dir(cache_dir) == 1);
    sh_modvideo_set_reader(mock_video_reader);

    sh_sha256_init(&sha);
    sh_sha256_update(&sha, FAKE_BK2, sizeof FAKE_BK2 - 1);
    sh_sha256_hex(&sha, expected_hex, 64);

    /* 1. Mod-served .bk2 (even when InitFromFile defaulted extensionless videoMap to .bik) */
    memset(fake_cin, 0, sizeof fake_cin);
    *(const char **)(fake_cin + SH_CINEMATIC_FILENAME_DATA_OFF) = mod_bik_defaulted;
    g_observed_bink_path[0] = '\0';
    CHECK(sh_modvideo_invoke_init(fake_cin, mock_bink_init) == 1);
    /* Pointer at cinematic + 0x18 must be restored after InitFromBinkFile returns */
    CHECK(*(const char **)(fake_cin + SH_CINEMATIC_FILENAME_DATA_OFF) == mod_bik_defaulted);
    CHECK(strlen(g_observed_bink_path) > 0 && strlen(g_observed_bink_path) <= SH_MODVIDEO_OSPATH_CAP);
    CHECK(g_observed_bink_path[1] == ':');
    CHECK(strstr(g_observed_bink_path, expected_hex) != NULL);
    CHECK(strstr(g_observed_bink_path, ".bk2") != NULL);
    {
        FILE *fp = fopen(g_observed_bink_path, "rb");
        unsigned char buf[128];
        size_t n = 0;
        CHECK(fp != NULL);
        if (fp) {
            n = fread(buf, 1, sizeof buf, fp);
            fclose(fp);
            CHECK(n == sizeof FAKE_BK2 - 1 && !memcmp(buf, FAKE_BK2, n));
        }
    }

    /* 2. Repeat call hits content-addressed cache and produces identical OS path */
    {
        char second_path[512];
        CHECK(sh_modvideo_resolve("mods\\K8MONITR\\screens\\reactor.bk2", second_path, sizeof second_path) == 1);
        CHECK(!_stricmp(second_path, g_observed_bink_path));
    }

    /* 3. Mod-served .bik under video/ prefix */
    memset(fake_cin, 0, sizeof fake_cin);
    *(const char **)(fake_cin + SH_CINEMATIC_FILENAME_DATA_OFF) = mod_hud;
    g_observed_bink_path[0] = '\0';
    CHECK(sh_modvideo_invoke_init(fake_cin, mock_bink_init) == 1);
    CHECK(*(const char **)(fake_cin + SH_CINEMATIC_FILENAME_DATA_OFF) == mod_hud);
    CHECK(strstr(g_observed_bink_path, ".bik") != NULL);

    /* 4. Stock video passes straight through untouched */
    memset(fake_cin, 0, sizeof fake_cin);
    *(const char **)(fake_cin + SH_CINEMATIC_FILENAME_DATA_OFF) = stock_vid;
    g_observed_bink_path[0] = '\0';
    CHECK(sh_modvideo_invoke_init(fake_cin, mock_bink_init) == 1);
    CHECK(!strcmp(g_observed_bink_path, stock_vid));
    CHECK(*(const char **)(fake_cin + SH_CINEMATIC_FILENAME_DATA_OFF) == stock_vid);

    /* 5. Path traversal is rejected cleanly */
    {
        char out[260];
        CHECK(sh_modvideo_resolve(traversal, out, sizeof out) == 0);
    }

    sh_modvideo_set_reader(NULL);
    sh_modvideo_set_cache_dir(NULL);
}

/* =========================================================================
 * 3. Backward-Compatible 3-Basis Directional RNM (world_irradiance.inc)
 * ========================================================================= */

typedef struct wbuf { unsigned char *p; size_t n, cap; } wbuf;
static void wput(wbuf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->n + n) cap *= 2;
        b->p = (unsigned char *)realloc(b->p, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void wbe32(wbuf *b, uint32_t v)
{
    unsigned char x[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v };
    wput(b, x, 4);
}
static void wle32(wbuf *b, uint32_t v) { wput(b, &v, 4); }
static void wstr(wbuf *b, const char *s) { wle32(b, (uint32_t)strlen(s)); wput(b, s, strlen(s)); }
static uint32_t wrd_be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static unsigned wdecl_sum(const char *t, size_t n)
{
    while (n && (t[n - 1] == ' ' || t[n - 1] == '\r' || t[n - 1] == '\n')) n--;
    return sh_mb_md5fold(t, n);
}

static const char WORLD_DECL[] =
    "{\n\tparms {\n\t\tstageSort\tsortCoverage\n\t}\n"
    "\thlsl_vp {\n\t\tCOMMON_VERTEX_OUTPUT;\n\t}\n"
    "\thlsl_fp {\n\t\tCOMPUTE_SHADING;\n\t}\n}";

static const char WORLD_VERT_STOCK[] =
    "#version 450 core\n"
    "layout( location = 3 ) in vec4 in_Color;\n"
    "layout( location = 10 ) out vec4 vofi_TexCoord8;\n"
    "layout( location = 11 ) out vec4 vofi_TexCoord9;\n"
    "layout( location = 12 ) out vec4 vofi_TexCoord10;\n"
    "void main() {\n"
    "\tvofi_TexCoord8 = vec4( 0.0 );\n"
    "\tvofi_TexCoord9 = vec4( 0.0 );\n"
    "\tvofi_TexCoord10 = vec4( 0.0 );\n"
    "\tgl_Position.y = -gl_Position.y;\n"
    "}\n";

static const char WORLD_VERT_RNM[] =
    "#version 450 core\n"
    "layout( location = 3 ) in vec4 in_Color;\n"
    "layout( location = 6 ) in vec4 in_Color2;\n"
    "layout( location = 10 ) out vec4 vofi_TexCoord8;\n"
    "layout( location = 11 ) out vec4 vofi_TexCoord9;\n"
    "layout( location = 12 ) out vec4 vofi_TexCoord10;\n"
    "void main() {\n"
    "\tvofi_TexCoord8 = vec4( 0.0 );\n"
    "\tvofi_TexCoord9 = vec4( 0.0 );\n"
    "\tvofi_TexCoord10 = vec4( 0.0 );\n"
    "\tgl_Position.y = -gl_Position.y;\n"
    "}\n";

static const char WORLD_FRAG[] = "#version 450 core\nvoid main() {}\n";

/* Minimal valid SPIR-V fragment module */
static const uint32_t MIN_FRAG_SPV[] = {
    0x07230203u, 0x00010000u, 0x00000000u, 0x00000006u, 0x00000000u,
    0x00020011u, 1u,                                   /* OpCapability Shader */
    0x0003000eu, 0u, 1u,                               /* OpMemoryModel Logical GLSL450 */
    0x0005000fu, 4u, 4u, 0x6e69616du, 0u,              /* OpEntryPoint Fragment %4 "main" */
    0x00030010u, 4u, 7u,                               /* OpExecutionMode %4 OriginUpperLeft */
    0x00020013u, 2u,                                   /* %2 = OpTypeVoid */
    0x00030021u, 3u, 2u,                               /* %3 = OpTypeFunction %2 */
    0x00050036u, 2u, 4u, 0u, 3u,                       /* %4 = OpFunction %2 None %3 */
    0x000200f8u, 5u,                                   /* %5 = OpLabel */
    0x000100fdu,                                       /* OpReturn */
    0x00010038u                                        /* OpFunctionEnd */
};

/* Build a valid world vertex SPIR-V module matching wl_splice's exact contract,
 * optionally declaring `in_Color2` (%18) as a secondary vec4 Input variable. */
static void build_world_vert_spv(wbuf *out, const char *glsl_text, int with_color2)
{
    wbuf w = { 0 };
#define INS(op, ...) do {                                              \
    const uint32_t a_[] = { __VA_ARGS__ };                             \
    uint32_t n_ = (uint32_t)(sizeof a_ / sizeof a_[0]) + 1u;           \
    wle32(&w, (n_ << 16) | (uint32_t)(op));                            \
    for (size_t i_ = 0; i_ < sizeof a_ / sizeof a_[0]; ++i_)           \
        wle32(&w, a_[i_]);                                             \
} while (0)

    /* Header: magic, version 1.0, generator 0, bound 24, schema 0 */
    wle32(&w, 0x07230203u); wle32(&w, 0x00010000u); wle32(&w, 0u); wle32(&w, 24u); wle32(&w, 0u);
    INS(17, 1u);                         /* OpCapability Shader */
    INS(14, 0u, 1u);                     /* OpMemoryModel Logical GLSL450 */
    /* OpEntryPoint Vertex(0) %4 "main" %10(tc8) %11(tc9) %12(tc10) */
    INS(15, 0u, 4u, 0x6e69616du, 0u, 10u, 11u, 12u);

    /* OpName / OpMemberName */
    INS(5, 4u, 0x6e69616du, 0u);                                                       /* "main" */
    INS(5, 9u, 0x435f6e69u, 0x726f6c6fu, 0u);                                          /* "in_Color" */
    if (with_color2)
        INS(5, 18u, 0x435f6e69u, 0x726f6c6fu, 0x00000032u);                            /* "in_Color2" */
    INS(5, 10u, 0x69666f76u, 0x7865545fu, 0x726f6f43u, 0x00003864u);                   /* "vofi_TexCoord8" */
    INS(5, 11u, 0x69666f76u, 0x7865545fu, 0x726f6f43u, 0x00003964u);                   /* "vofi_TexCoord9" */
    INS(5, 12u, 0x69666f76u, 0x7865545fu, 0x726f6f43u, 0x00303164u);                   /* "vofi_TexCoord10" */
    INS(6, 13u, 0u, 0x64726168u, 0x65726177u, 0x6e696b73u, 0x676e696eu, 0u);           /* member 0: "hardwareskinning" */
    INS(5, 15u, 0x71657266u, 0x68676948u, 0x7265765fu, 0x55786574u,
               0x6f66696eu, 0x00736d72u);                                              /* "freqHigh_vertexUniforms" */

    /* Types, constants, variables */
    INS(19, 2u);                         /* %2 = OpTypeVoid */
    INS(33, 3u, 2u);                     /* %3 = OpTypeFunction %2 */
    INS(22, 6u, 32u);                    /* %6 = OpTypeFloat 32 */
    INS(23, 7u, 6u, 4u);                 /* %7 = OpTypeVector %6 4 */
    INS(32, 8u, 1u, 7u);                 /* %8 = OpTypePointer Input %7 */
    INS(32, 16u, 3u, 7u);                /* %16 = OpTypePointer Output %7 */
    INS(30, 13u, 7u);                    /* %13 = OpTypeStruct %7 */
    INS(32, 14u, 2u, 13u);               /* %14 = OpTypePointer Uniform %13 */
    INS(43, 6u, 19u, 0u);                /* %19 = OpConstant %6 0.0 */
    INS(44, 7u, 20u, 19u, 19u, 19u, 19u);/* %20 = OpConstantComposite %7 0 0 0 0 (zero4) */
    INS(43, 6u, 21u, 0x3f000000u);       /* %21 = OpConstant %6 0.5 */
    INS(44, 7u, 22u, 21u, 21u, 21u, 21u);/* %22 = OpConstantComposite %7 0.5 0.5 0.5 0.5 (probe_val) */

    INS(59, 8u, 9u, 1u);                 /* %9 = OpVariable %8 Input (in_Color) */
    if (with_color2)
        INS(59, 8u, 18u, 1u);            /* %18 = OpVariable %8 Input (in_Color2) */
    INS(59, 16u, 10u, 3u);               /* %10 = OpVariable %16 Output (vofi_TexCoord8) */
    INS(59, 16u, 11u, 3u);               /* %11 = OpVariable %16 Output (vofi_TexCoord9) */
    INS(59, 16u, 12u, 3u);               /* %12 = OpVariable %16 Output (vofi_TexCoord10) */
    INS(59, 14u, 15u, 2u);               /* %15 = OpVariable %14 Uniform (freqHigh_vertexUniforms) */

    /* main(): simulate probe branch + fallback zero4 branch + final merge block before OpReturn */
    INS(54, 2u, 4u, 0u, 3u);             /* %4 = OpFunction */
    INS(248, 5u);                        /* %5 = OpLabel (simulated SH probe branch: distinct per-band values) */
    INS(62, 10u, 22u);                   /* OpStore tc8 probe_val */
    INS(62, 11u, 20u);                   /* OpStore tc9 zero4 (distinct from tc8) */
    INS(62, 12u, 22u);                   /* OpStore tc10 probe_val */
    INS(249, 17u);                       /* OpBranch %17 */
    INS(248, 17u);                       /* %17 = OpLabel (fallback irradiance store matched by wl_splice) */
    INS(62, 10u, 20u);                   /* OpStore tc8 zero4 */
    INS(62, 11u, 20u);                   /* OpStore tc9 zero4 */
    INS(62, 12u, 20u);                   /* OpStore tc10 zero4 */
    INS(249, 23u);                       /* OpBranch %23 */
    INS(248, 23u);                       /* %23 = OpLabel (tail before OpReturn) */
    wle32(&w, (1u << 16) | 253u);        /* OpReturn */
    wle32(&w, (1u << 16) | 56u);         /* OpFunctionEnd */
#undef INS

    memset(out, 0, sizeof *out);
    wbe32(out, 4u);
    wbe32(out, sh_mb_md5fold(glsl_text, strlen(glsl_text)));
    wbe32(out, 0x12345678u);
    wbe32(out, (uint32_t)w.n);
    wput(out, w.p, w.n);
    free(w.p);
}

static void build_world_cooked(wbuf *b, const char *decl, const char *vert_glsl)
{
    int s, g, i;
    uint32_t block[48];
    memset(b, 0, sizeof *b);
    wbe32(b, 0xb68800adu);
    wbe32(b, wdecl_sum(decl, strlen(decl)));
    wbe32(b, 0);
    wstr(b, "");
    wbe32(b, 0); wbe32(b, 0);
    wput(b, "", 1);
    wbe32(b, 1);
    { unsigned char fl[2] = { 1, 15 }; wput(b, fl, 2); }
    wstr(b, "stagesort"); wstr(b, "sortcoverage"); wstr(b, "");
    for (s = 0; s < 3; s++)
        for (g = 0; g < 7; g++) {
            if (s == 0 && g == 0) { wbe32(b, 1); wstr(b, "hardwareskinning"); continue; }
            wbe32(b, 0);
        }
    wbe32(b, 0);
    wbe32(b, 0);
    wbe32(b, 0); wbe32(b, 0); /* 0 permutations */
    wbe32(b, 0);
    memset(block, 0, sizeof block);
    block[5] = 1;
    for (i = 6; i < 27; i++) block[i] = 0xffffffffu;
    block[6] = 0;
    block[27] = 1;
    for (i = 0; i < 48; i++) wbe32(b, block[i]);
    { unsigned char h[10] = { 0, 0, 0, 0x1f, 0xff, 0xff, 0xff, 0xff, 0, 0x0b }; wput(b, h, 10); wstr(b, vert_glsl); }
    { unsigned char h[10] = { 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0, 0x03 }; wput(b, h, 10); wstr(b, WORLD_FRAG); }
    { unsigned char h[10] = { 0 }; wput(b, h, 10); wstr(b, ""); }
    for (i = 0; i < 9; i++) wbe32(b, i == 1 || i == 2 || i == 3 ? 1 : i == 8 ? 0 : 0xffffffffu);
}

static wbuf g_wbin, g_wvspv, g_wfspv;
static char *g_stock_vspv_path, *g_stock_fspv_path;
static int world_fake_reader(const char *path, unsigned char **bytes, size_t *len)
{
    const void *src = NULL;
    size_t n = 0;
    if (!_stricmp(path, "generated/decls/renderparm/stagesort.decl")) {
        static const char parm[] = "{\n\tinteger \"0\"\n}\n";
        src = parm; n = sizeof parm - 1;
    } else if (!_stricmp(path, "generated/decls/renderprog/outside.decl")) {
        src = WORLD_DECL; n = sizeof WORLD_DECL - 1;
    } else if (!_stricmp(path, "generated/renderprogs/outside_pc_vulkan.bin")) {
        src = g_wbin.p; n = g_wbin.n;
    } else if (g_stock_vspv_path && !_stricmp(path, g_stock_vspv_path)) {
        src = g_wvspv.p; n = g_wvspv.n;
    } else if (g_stock_fspv_path && !_stricmp(path, g_stock_fspv_path)) {
        src = g_wfspv.p; n = g_wfspv.n;
    } else {
        return SH_MB_STOCK_ABSENT;
    }
    *bytes = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!*bytes) return SH_MB_STOCK_UNAVAILABLE;
    memcpy(*bytes, src, n);
    (*bytes)[n] = 0;
    *len = n;
    return SH_MB_STOCK_OK;
}

/* Tiny SPIR-V evaluator for world_irradiance.inc's main() to prove exact runtime math on
 * legacy bmodels (in_Color2 = {1, 1, 0, 0}, w == 0) and RNM-baked bmodels (w > 0). */
typedef struct spv_val { float f[4]; int b; uint32_t ptr_var; } spv_val;

static void eval_world_spv(const uint32_t *words, size_t nwords,
                           const float in_color[4], const float in_color2[4], float hw_skin_x,
                           float out_tc8[4], float out_tc9[4], float out_tc10[4],
                           int *entry_has_color2)
{
    uint32_t bound = words[3];
    spv_val *reg = (spv_val *)calloc(bound + 8, sizeof *reg);
    size_t at = 5, main_at = 0;

    *entry_has_color2 = 0;
    while (at < nwords) {
        uint32_t op = words[at] & 0xffffu, cnt = words[at] >> 16;
        if (!cnt || at + cnt > nwords) break;
        if (op == 15 && words[at + 1] == 0u) { /* OpEntryPoint Vertex */
            for (uint32_t k = 5; k < cnt; ++k)
                if (words[at + k] == 18u) *entry_has_color2 = 1;
        } else if (op == 43) { /* OpConstant */
            uint32_t id = words[at + 2];
            if (id < bound) memcpy(&reg[id].f[0], &words[at + 3], 4);
        } else if (op == 44) { /* OpConstantComposite */
            uint32_t id = words[at + 2];
            if (id < bound) {
                for (uint32_t k = 0; k < 4 && 3 + k < cnt; ++k)
                    reg[id].f[k] = reg[words[at + 3 + k]].f[0];
            }
        } else if (op == 54 && words[at + 2] == 4u) { /* OpFunction %4 (main) */
            main_at = at + cnt;
        }
        at += cnt;
    }

    memcpy(reg[9].f, in_color, 16);
    if (18u < bound) memcpy(reg[18].f, in_color2, 16);
    reg[15].f[0] = hw_skin_x;

    at = main_at;
    while (at && at < nwords) {
        uint32_t op = words[at] & 0xffffu, cnt = words[at] >> 16;
        if (!cnt || at + cnt > nwords || op == 253 || op == 56) break; /* OpReturn / OpFunctionEnd */
        if (op == 65) { /* OpAccessChain */
            reg[words[at + 2]].ptr_var = words[at + 3];
        } else if (op == 61) { /* OpLoad */
            uint32_t dst = words[at + 2], src = words[at + 3];
            if (reg[src].ptr_var) src = reg[src].ptr_var;
            memcpy(reg[dst].f, reg[src].f, 16);
        } else if (op == 62) { /* OpStore */
            uint32_t dst = words[at + 1], src = words[at + 2];
            memcpy(reg[dst].f, reg[src].f, 16);
        } else if (op == 79) { /* OpVectorShuffle */
            uint32_t dst = words[at + 2], v1 = words[at + 3], v2 = words[at + 4];
            for (uint32_t k = 0; k + 5 < cnt && k < 4; ++k) {
                uint32_t idx = words[at + 5 + k];
                reg[dst].f[k] = idx < 4 ? reg[v1].f[idx] : reg[v2].f[idx - 4];
            }
        } else if (op == 80) { /* OpCompositeConstruct */
            uint32_t dst = words[at + 2];
            for (uint32_t k = 0; k + 3 < cnt && k < 4; ++k)
                reg[dst].f[k] = reg[words[at + 3 + k]].f[0];
        } else if (op == 81) { /* OpCompositeExtract */
            uint32_t dst = words[at + 2], src = words[at + 3], idx = words[at + 4];
            reg[dst].f[0] = idx < 4 ? reg[src].f[idx] : 0.0f;
        } else if (op == 133) { /* OpFMul */
            uint32_t dst = words[at + 2], a = words[at + 3], b = words[at + 4];
            for (int k = 0; k < 4; ++k) reg[dst].f[k] = reg[a].f[k] * reg[b].f[k];
        } else if (op == 142) { /* OpVectorTimesScalar */
            uint32_t dst = words[at + 2], v = words[at + 3], s = words[at + 4];
            for (int k = 0; k < 4; ++k) reg[dst].f[k] = reg[v].f[k] * reg[s].f[0];
        } else if (op == 180) { /* OpFOrdEqual */
            uint32_t dst = words[at + 2], a = words[at + 3], b = words[at + 4];
            reg[dst].b = (reg[a].f[0] == reg[b].f[0]);
        } else if (op == 249 || op == 250) { /* OpBranch / OpBranchConditional */
            uint32_t target = (op == 249) ? words[at + 1] : (reg[words[at + 1]].b ? words[at + 2] : words[at + 3]);
            size_t scan = main_at;
            while (scan < nwords) {
                uint32_t sop = words[scan] & 0xffffu, scnt = words[scan] >> 16;
                if (!scnt) break;
                if (sop == 248 && words[scan + 1] == target) { at = scan + scnt; goto next_ins; }
                scan += scnt;
            }
            break;
        }
        at += cnt;
    next_ins:;
    }

    memcpy(out_tc8, reg[10].f, 16);
    memcpy(out_tc9, reg[11].f, 16);
    memcpy(out_tc10, reg[12].f, 16);
    free(reg);
}

static int nearf(float a, float b) { return fabsf(a - b) < 1e-6f; }

static void test_world_irradiance_rnm(void)
{
    char *vv_path = sh_mb_spirv_request("snapmapplus/world/outside", ".vspv");
    g_stock_vspv_path = sh_mb_spirv_request("outside", ".vspv");
    g_stock_fspv_path = sh_mb_spirv_request("outside", ".fspv");

    /* Build shared minimal fragment SPIR-V container */
    memset(&g_wfspv, 0, sizeof g_wfspv);
    wbe32(&g_wfspv, 4u);
    wbe32(&g_wfspv, sh_mb_md5fold(WORLD_FRAG, strlen(WORLD_FRAG)));
    wbe32(&g_wfspv, 0x12345678u);
    wbe32(&g_wfspv, (uint32_t)sizeof MIN_FRAG_SPV);
    wput(&g_wfspv, MIN_FRAG_SPV, sizeof MIN_FRAG_SPV);

    /* Case A: Stock world vertex permutation WITHOUT in_Color2 -> graceful zero4 fallback */
    build_world_cooked(&g_wbin, WORLD_DECL, WORLD_VERT_STOCK);
    build_world_vert_spv(&g_wvspv, WORLD_VERT_STOCK, 0);
    sh_modprog_set_reader(world_fake_reader);
    {
        unsigned char *d = NULL, *b = NULL, *v = NULL;
        size_t dn = 0, bn = 0, vn = 0, off[3], len[3];
        float tc8[4], tc9[4], tc10[4];
        const float c1[4] = { 0.5f, 0.25f, 1.0f, 0.5f }, c2[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        int entry_c2 = 0, got_v = 0;

        CHECK(sh_modprog_read("generated/decls/renderprog/snapmapplus/world/outside.decl", &d, &dn) == SH_MB_STOCK_OK);
        CHECK(sh_modprog_read("generated/renderprogs/snapmapplus/world/outside_pc_vulkan.bin", &b, &bn) == SH_MB_STOCK_OK);
        got_v = sh_modprog_read(vv_path, &v, &vn) == SH_MB_STOCK_OK;
        if (!got_v) fprintf(stderr, "  Case A vspv cause: %s\n", sh_modprog_cause());
        CHECK(got_v);
        if (d && b && v && sh_mb_rp_stages(b, bn, off, len) == 1) {
            const char *vstage = (const char *)b + off[0];
            CHECK(strstr((const char *)d, "vertex.color2.xyz * vertex.color2.xyz * ( vertex.color2.w * vertex.color2.w * 4.0 )") != NULL);
            /* Without in_Color2 declared in GLSL, wl_glsl must NOT reference undefined in_Color2 */
            CHECK(strstr(vstage, "in_Color2") == NULL);
            CHECK(strstr(vstage, "vofi_TexCoord9 = vec4( 0.0 );") != NULL);
            CHECK(wrd_be32(v + 4) == sh_mb_md5fold(b + off[0], len[0]));

            eval_world_spv((const uint32_t *)(v + 16), (vn - 16) / 4, c1, c2, 0.0f, tc8, tc9, tc10, &entry_c2);
            CHECK(entry_c2 == 0);
            CHECK(nearf(tc8[0], 0.25f) && nearf(tc8[1], 0.0625f) && nearf(tc8[2], 0.0f + 1.0f) && nearf(tc8[3], 0.0f));
            CHECK(nearf(tc9[0], 0.0f) && nearf(tc9[1], 0.0f) && nearf(tc9[2], 0.0f) && nearf(tc9[3], 0.0f));
            CHECK(nearf(tc10[0], 0.0f) && nearf(tc10[1], 0.0f) && nearf(tc10[2], 0.0f) && nearf(tc10[3], 0.0f));
        }
        if (d) HeapFree(GetProcessHeap(), 0, d);
        if (b) HeapFree(GetProcessHeap(), 0, b);
        if (v) HeapFree(GetProcessHeap(), 0, v);
    }
    free(g_wbin.p); free(g_wvspv.p);

    /* Case B: RNM world vertex module WITH in_Color2 -> decodes rgb^2 * (w*2)^2 & backward-compat w==0 -> 0.0 */
    build_world_cooked(&g_wbin, WORLD_DECL, WORLD_VERT_RNM);
    build_world_vert_spv(&g_wvspv, WORLD_VERT_RNM, 1);
    sh_modprog_set_reader(world_fake_reader);
    {
        unsigned char *d = NULL, *b = NULL, *v = NULL;
        size_t dn = 0, bn = 0, vn = 0, off[3], len[3];
        float tc8[4], tc9[4], tc10[4];
        const float c1[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
        const float legacy_bmodel_c2[4] = { 1.0f, 1.0f, 0.0f, 0.0f }; /* {0xFF, 0xFF, 0x00, 0x00} -> w == 0.0 */
        const float rnm_baked_c2[4] = { 0.5f, 0.25f, 1.0f, 0.75f };   /* scale = (0.75 * 2)^2 = 2.25 */
        int entry_c2 = 0, got_v = 0;

        CHECK(sh_modprog_read("generated/decls/renderprog/snapmapplus/world/outside.decl", &d, &dn) == SH_MB_STOCK_OK);
        CHECK(sh_modprog_read("generated/renderprogs/snapmapplus/world/outside_pc_vulkan.bin", &b, &bn) == SH_MB_STOCK_OK);
        got_v = sh_modprog_read(vv_path, &v, &vn) == SH_MB_STOCK_OK;
        if (!got_v) fprintf(stderr, "  Case B vspv cause: %s\n", sh_modprog_cause());
        CHECK(got_v);
        if (d && b && v && sh_mb_rp_stages(b, bn, off, len) == 1) {
            const char *vstage = (const char *)b + off[0];
            CHECK(strstr(vstage, "vofi_TexCoord9 = vec4( in_Color2.xyz * in_Color2.xyz * ( in_Color2.w * in_Color2.w * 4.0 ), 0.0 );") != NULL);
            CHECK(wrd_be32(v + 4) == sh_mb_md5fold(b + off[0], len[0]));

            /* Subcase B1: Legacy .bmodel room with in_Color2 = {0xFF, 0xFF, 0x00, 0x00} -> exact vec4(0.0) */
            eval_world_spv((const uint32_t *)(v + 16), (vn - 16) / 4, c1, legacy_bmodel_c2, 0.0f, tc8, tc9, tc10, &entry_c2);
            CHECK(entry_c2 == 1);
            CHECK(nearf(tc8[0], 0.25f) && nearf(tc8[1], 0.25f) && nearf(tc8[2], 0.25f) && nearf(tc8[3], 0.0f));
            CHECK(tc9[0] == 0.0f && tc9[1] == 0.0f && tc9[2] == 0.0f && tc9[3] == 0.0f);
            CHECK(tc10[0] == 0.0f && tc10[1] == 0.0f && tc10[2] == 0.0f && tc10[3] == 0.0f);

            /* Subcase B2: RNM-baked room with directional irradiance in in_Color2 */
            eval_world_spv((const uint32_t *)(v + 16), (vn - 16) / 4, c1, rnm_baked_c2, 0.0f, tc8, tc9, tc10, &entry_c2);
            CHECK(nearf(tc9[0], 0.25f * 2.25f) && nearf(tc9[1], 0.0625f * 2.25f) &&
                  nearf(tc9[2], 1.0f * 2.25f) && nearf(tc9[3], 0.0f));

            /* Subcase B3: Skinned dynamic actor (hardwareskinning.x == 1.0) leaves probe values intact */
            eval_world_spv((const uint32_t *)(v + 16), (vn - 16) / 4, c1, rnm_baked_c2, 1.0f, tc8, tc9, tc10, &entry_c2);
            CHECK(nearf(tc8[0], 0.0f) && nearf(tc9[0], 0.0f) && nearf(tc10[0], 0.0f));
        }
        if (d) HeapFree(GetProcessHeap(), 0, d);
        if (b) HeapFree(GetProcessHeap(), 0, b);
        if (v) HeapFree(GetProcessHeap(), 0, v);
    }
    sh_modprog_set_reader(NULL);
    free(g_wbin.p); free(g_wvspv.p); free(g_wfspv.p);
    free(vv_path); free(g_stock_vspv_path); free(g_stock_fspv_path);
    g_stock_vspv_path = NULL; g_stock_fspv_path = NULL;
}

int main(void)
{
    test_livelink_pipe();
    test_modvideo_detour();
    test_world_irradiance_rnm();
    if (g_failed) {
        fprintf(stderr, "livelink_rnm_video_test: %d of %d check(s) FAILED\n", g_failed, g_checks);
        return 1;
    }
    printf("livelink_rnm_video_test: OK (%d checks)\n", g_checks);
    return 0;
}
