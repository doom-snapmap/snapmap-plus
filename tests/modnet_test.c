/* modnet_test -- the WinHTTP store client against a loopback stub of the store (mod_store_stub.h): URL and argument
 * rules, a unit's archive request, injected failures, cancel, and the job helper. The optional --idle-timeout and
 * --slow-progress cases exercise the real 30-second file download timeout. */
#include "heap_out.h"
#include "mod_store_stub.h"
#include "../src/backend/modnet.h"
#include "../src/backend/modsalt.h"
#include "mod_test_util.h"
#include "../src/backend/modbundle.h"
#include "../src/common/text.h"

static int g_failed, g_checks;
#define CHECK(expr) do {                                                         \
    g_checks++;                                                                  \
    if (!(expr)) {                                                               \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
        g_failed++;                                                              \
    }                                                                            \
} while (0)

/* Log sink: every line is kept so the test can check no secret is logged. */
static char g_log[64 * 1024];
static size_t g_log_n;
void backend_log(const char *line)
{
    size_t n = line ? strlen(line) : 0;
    if (n && g_log_n + n + 2 < sizeof g_log) { memcpy(g_log + g_log_n, line, n); g_log_n += n; g_log[g_log_n++] = '\n'; g_log[g_log_n] = 0; }
}

/* ---- Claim First's store calls: signed parts, quota against rate, the claim read ---- */

static struct {
    int n;
    char method[8][8], route[8][200], sha[8][MODNET_HASH_HEX + 1], ts[8][24];
} g_sig;

static int t_sign(void *c, const char *method, const char *route, const char *ts, const char *body_sha, wchar_t **headers)
{
    (void)c;
    if (g_sig.n < 8) {
        strcpy_s(g_sig.ts[g_sig.n], sizeof g_sig.ts[0], ts ? ts : "");
        strcpy_s(g_sig.method[g_sig.n], sizeof g_sig.method[0], method);
        strncpy_s(g_sig.route[g_sig.n], sizeof g_sig.route[0], route, _TRUNCATE);
        strcpy_s(g_sig.sha[g_sig.n], sizeof g_sig.sha[0], body_sha);
    }
    g_sig.n++;
    *headers = ts ? sh_wtextf(L"X-Publisher-Key: test\r\nX-Publisher-Name: tester\r\nX-Publisher-Signature: %S\r\nX-SP-Timestamp: %S\r\n", body_sha, ts)
                  : sh_wtextf(L"X-Publisher-Key: test\r\nX-Publisher-Name: tester\r\nX-Publisher-Signature: %S\r\n", body_sha);
    return *headers != NULL;
}

static int g_claim_mode, g_read_mode, g_puts;
static char g_put_heads[4][1024];

static int cf_route(SOCKET s, const char *method, const char *path, const char *body, size_t len)
{
    (void)body;
    (void)len;
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/map/claim") && g_claim_mode) {
        switch (g_claim_mode) {
        case 1: stub_json(s, 403, "{\"error\":\"quota\",\"claimedBytes\":1048576000,\"limitBytes\":1073741824}"); break;
        case 2: stub_json(s, 403, "{\"error\":\"quota\",\"message\":\"Your publishing key holds 1 GB of 1 GB.\"}"); break;
        case 3: stub_json(s, 429, "{\"error\":\"too many claims; try again later\"}"); break;
        default: stub_json(s, 403, "{\"error\":\"the claim secret does not match\"}"); break;
        }
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/mods/map/claim?ref=", 20)) {
        int secret = g_stub.head && strstr(g_stub.head, "X-Claim-Secret: " "abababababababababababababababababababababababababababababababab");
        int signed_ = g_stub.head && strstr(g_stub.head, "X-Publisher-Signature: ");
        if (strcmp(path + 20, "pending%3A0123abcd") || !secret || !signed_) { stub_json(s, 400, "{\"error\":\"bad read\"}"); return 1; }
        switch (g_read_mode) {
        case 1:
            stub_json(s, 200, "{\"ref\":\"pending:0123abcd\",\"rev\":4,\"state\":\"active\",\"units\":["
                              "\"2222222222222222222222222222222222222222222222222222222222222222\","
                              "\"1111111111111111111111111111111111111111111111111111111111111111\"]}");
            break;
        case 2:
            stub_json(s, 200, "{\"ref\":\"pending:0123abcd\",\"rev\":7,\"state\":\"released\",\"digest\":"
                              "\"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\"}");
            break;
        case 3: stub_json(s, 404, "{\"error\":\"no such claim\"}"); break;
        default: stub_json(s, 200, "{\"ref\":\"pending:0123abcd\",\"state\":\"active\"}"); break;
        }
        return 1;
    }
    if (!strcmp(method, "POST") && strstr(path, "/parts") && !strncmp(path, "/mods/blob/", 11) && !strstr(path, "/parts/")) {
        stub_json(s, 200, "{\"partSize\":4,\"parts\":3,\"have\":[2]}");
        return 1;
    }
    if (!strcmp(method, "PUT") && strstr(path, "/parts/")) {
        if (g_puts < 4) strncpy_s(g_put_heads[g_puts], sizeof g_put_heads[0], g_stub.head ? g_stub.head : "", _TRUNCATE);
        g_puts++;
        stub_json(s, 200, "{}");
        return 1;
    }
    if (!strcmp(method, "POST") && strstr(path, "/complete") && !strncmp(path, "/mods/blob/", 11)) {
        stub_json(s, 200, "{}");
        return 1;
    }
    return 0;
}


/* ---- job helper ---- */

static volatile LONG g_job_progress_calls, g_job_done_result = 12345, g_job_ran;

static void job_progress(void *ctx, unsigned long long done, unsigned long long total)
{
    (void)ctx; (void)done; (void)total;
    InterlockedIncrement(&g_job_progress_calls);
}

static int job_body(void *ctx, const modnet_io *io)
{
    int i;
    (void)ctx;
    InterlockedExchange(&g_job_ran, 1);
    if (io->progress) io->progress(io->context, 1, 2);
    for (i = 0; i < 500; i++) {
        if (io->cancel && InterlockedCompareExchange(io->cancel, 0, 0)) return MODNET_E_CANCELLED;
        Sleep(10);
    }
    return MODNET_OK;
}

static void job_done(void *ctx, int result)
{
    (void)ctx;
    InterlockedExchange(&g_job_done_result, result);
}

static int quick_body(void *ctx, const modnet_io *io) { (void)ctx; (void)io; return 7; }

static unsigned long long g_pr_done, g_pr_total;
static int g_pr_calls;
static HANDLE wrote_prefix, release_server;
static void progress(void *ctx, unsigned long long done, unsigned long long total)
{
    (void)ctx;
    g_pr_calls++;
    g_pr_done = done;
    g_pr_total = total;
    if (wrote_prefix && done == 5) SetEvent(wrote_prefix);
}

static const char stream_hash[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char stream_body[] = "abcdefghijklmno";
static int stream_end, stream_wrong, stream_ignore, stream_limit;

static void ranged_reply(SOCKET s, const char *headers)
{
    int start = 0, total = sizeof stream_body - 1, end = stream_end;
    const char *range = strstr(headers, "Range: bytes=");
    char head[256];
    if (range) sscanf_s(range, "Range: bytes=%d-", &start);
    if (stream_ignore) start = 0;
    if (start < 0 || start > end || end > total) return;
    if (range && !stream_ignore) {
        int last = total - 1;
        if (stream_limit && start + stream_limit < total) last = start + stream_limit - 1;
        if (end > last + 1) end = last + 1;
        snprintf(head, sizeof head, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %d-%d/%d\r\n"
                 "Content-Length: %d\r\nConnection: close\r\n\r\n",
                 start + stream_wrong, last, total, last-start+1);
    } else snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", total);
    send(s, head, (int)strlen(head), 0);
    send(s, stream_body + start, end - start, 0);
    if (release_server) WaitForSingleObject(release_server, 40000);
}

static void stalled_chunk_reply(SOCKET s, const char *headers)
{
    static const char first[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                                "5\r\nabcde\r\nA;x=slow";
    (void)headers;
    send(s, first, sizeof first - 1, 0);
    /* The connection carries traffic but the next chunk never delivers any payload. */
    for (int i = 0; i < 40 && WaitForSingleObject(release_server, 1000) == WAIT_TIMEOUT; i++)
        if (send(s, "x", 1, 0) != 1) break;
}

static void slow_reply(SOCKET s, const char *headers)
{
    static const char first[] = "HTTP/1.1 200 OK\r\nContent-Length: 15\r\nConnection: close\r\n\r\nabc";
    (void)headers;
    send(s, first, sizeof first - 1, 0);
    for (int i = 3; i < 15; i += 3) {
        Sleep(8000);
        if (send(s, stream_body + i, 3, 0) != 3) break;
    }
}

static unsigned char bulk_block[16384];
#define BULK_BLOCKS 256

static void bulk_reply(SOCKET s, const char *headers)
{
    char head[128];
    int n = snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                     sizeof bulk_block * BULK_BLOCKS);
    (void)headers;
    send(s, head, n, 0);
    for (int block = 0; block < BULK_BLOCKS; block++) {
        for (size_t off = 0; off < sizeof bulk_block; off += n) {
            n = send(s, (const char *)bulk_block + off, (int)(sizeof bulk_block - off), 0);
            if (n <= 0) return;
        }
    }
}

static void test_bulk_download(const char *tmp)
{
    char out[MAX_PATH * 2];
    unsigned char block[sizeof bulk_block];
    modnet_result result;
    modnet_io io = {NULL, progress, NULL};
    FILE *f = NULL;
    int blocks = 0;
    for (size_t i = 0; i < sizeof bulk_block; i++) bulk_block[i] = (unsigned char)(i * 41);
    snprintf(out, sizeof out, "%s\\bulk.part", tmp);
    g_stub.stream = bulk_reply;
    CHECK(modnet_get_blob(stream_hash, out, 0, &io, &result) == MODNET_OK && result.requests == 1);
    CHECK(result.received == sizeof bulk_block * BULK_BLOCKS && g_pr_done == result.received && g_pr_total == g_pr_done);
    CHECK(fopen_s(&f, out, "rb") == 0);
    if (f) {
        while (fread(block, 1, sizeof block, f) == sizeof block && !memcmp(block, bulk_block, sizeof block)) blocks++;
        CHECK(blocks == BULK_BLOCKS && feof(f));
        fclose(f);
    }
    printf("4 MiB in %.1f ms\n", result.ms);
    g_stub.stream = NULL;
}

static void test_resume_progress(const char *tmp)
{
    char out[MAX_PATH * 2], bytes[16] = {0};
    modnet_result r;
    modnet_io io = {NULL, progress, NULL};
    FILE *f = NULL;
    snprintf(out, sizeof out, "%s\\resume-test.part", tmp);
    g_stub.stream = ranged_reply;
    stream_end = 5;
    CHECK(modnet_get_blob(stream_hash, out, 0, &io, &r) != MODNET_OK);
    CHECK(g_pr_done == 5 && g_pr_total == 15);
    stream_end = 10;
    CHECK(modnet_get_blob(stream_hash, out, 5, &io, &r) != MODNET_OK);
    CHECK(g_pr_done == 10 && g_pr_total == 15);
    stream_end = 15;
    stream_wrong = 1;
    CHECK(modnet_get_blob(stream_hash, out, 10, &io, &r) == MODNET_E_PROTOCOL);
    CHECK(g_pr_done == 10);
    stream_wrong = 0;
    CHECK(modnet_get_blob(stream_hash, out, 10, &io, &r) == MODNET_OK && r.received == 5);
    CHECK(g_pr_done == 15 && g_pr_total == 15);
    stream_limit = 3;
    CHECK(modnet_get_blob(stream_hash, out, 5, &io, &r) == MODNET_OK && r.requests == 4 && r.received == 10);
    CHECK(g_pr_done == 15 && g_pr_total == 15);
    stream_limit = 0;
    stream_ignore = 1;
    CHECK(modnet_get_blob(stream_hash, out, 10, &io, &r) == MODNET_OK && r.requests == 1);
    CHECK(g_pr_done == 15 && g_pr_total == 15);
    CHECK(fopen_s(&f, out, "rb") == 0);
    if (f) { CHECK(fread(bytes, 1, sizeof bytes, f) == 15 && !memcmp(bytes, stream_body, 15)); fclose(f); }
    stream_ignore = 0;
    g_stub.stream = NULL;
}

typedef struct stalled_get {
    const char *out;
    volatile LONG cancel;
    int code;
    modnet_result result;
} stalled_get;

static const unsigned char selection[] = {0x05};

static DWORD WINAPI read_stalled(LPVOID context)
{
    stalled_get *get = context;
    modnet_io io = {&get->cancel, progress, NULL};
    get->code = modnet_get_unit_archive(stream_hash, selection, sizeof selection, get->out, 0, &io, &get->result);
    return 0;
}

static void test_stalled_download(const char *tmp, int idle_timeout)
{
    char out[MAX_PATH * 2], bytes[16] = {0};
    HANDLE worker;
    stalled_get get = {0};
    modnet_result resumed;
    FILE *f = NULL;
    ULONGLONG started, elapsed;
    snprintf(out, sizeof out, "%s\\stalled.part", tmp);
    get.out = out;
    wrote_prefix = CreateEventW(NULL, TRUE, FALSE, NULL);
    release_server = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(wrote_prefix && release_server);
    g_stub.stream = idle_timeout ? stalled_chunk_reply : ranged_reply;
    stream_end = 5;
    worker = CreateThread(NULL, 0, read_stalled, &get, 0, NULL);
    CHECK(worker && WaitForSingleObject(wrote_prefix, 2500) == WAIT_OBJECT_0);
    /* Let the worker enter its next WinHTTP read while the server remains open. */
    CHECK(WaitForSingleObject(worker, 250) == WAIT_TIMEOUT);
    started = GetTickCount64();
    if (!idle_timeout) InterlockedExchange(&get.cancel, 1);
    CHECK(WaitForSingleObject(worker, idle_timeout ? 35000 : 1500) == WAIT_OBJECT_0);
    elapsed = GetTickCount64() - started;
    SetEvent(release_server);
    WaitForSingleObject(worker, INFINITE);
    CHECK(get.code == (idle_timeout ? MODNET_E_TIMEOUT : MODNET_E_CANCELLED));
    CHECK(!idle_timeout || elapsed >= 28000);
    CHECK(get.result.received == 5);
    printf("%s after %llu ms, retained %llu bytes\n", idle_timeout ? "idle timeout" : "cancel", elapsed,
           get.result.received);
    CloseHandle(worker);
    EnterCriticalSection(&g_stub.cs);
    CloseHandle(wrote_prefix); CloseHandle(release_server);
    wrote_prefix = release_server = NULL;
    g_stub.stream = ranged_reply;
    stream_end = 15;
    LeaveCriticalSection(&g_stub.cs);
    CHECK(modnet_get_unit_archive(stream_hash, selection, sizeof selection, out, 5, NULL, &resumed) == MODNET_OK);
    CHECK(resumed.status == 206 && resumed.received == 10 && strstr(g_stub.last_get, "/archive?want=BQ"));
    CHECK(fopen_s(&f, out, "rb") == 0);
    if (f) { CHECK(fread(bytes, 1, sizeof bytes, f) == 15 && !memcmp(bytes, stream_body, 15)); fclose(f); }
    g_stub.stream = NULL;
}

static void test_slow_progress(const char *tmp)
{
    char out[MAX_PATH * 2], bytes[16] = {0};
    modnet_result result;
    modnet_io io = {NULL, progress, NULL};
    ULONGLONG started = GetTickCount64();
    FILE *f = NULL;
    snprintf(out, sizeof out, "%s\\slow.part", tmp);
    g_stub.stream = slow_reply;
    g_pr_calls = 0;
    CHECK(modnet_get_blob(stream_hash, out, 0, &io, &result) == MODNET_OK && result.received == 15);
    CHECK(GetTickCount64() - started >= 31000);
    CHECK(g_pr_calls >= 5 && g_pr_done == 15 && g_pr_total == 15);
    CHECK(fopen_s(&f, out, "rb") == 0);
    if (f) { CHECK(fread(bytes, 1, sizeof bytes, f) == 15 && !memcmp(bytes, stream_body, 15)); fclose(f); }
    printf("active download finished after %llu ms\n", GetTickCount64() - started);
    g_stub.stream = NULL;
}

/* ---- the account and Workshop routes, the manifest by range, the background lane ---- */

static unsigned char g_zip[256];
static size_t g_zip_len;
static volatile LONG g_ws_requests;

static int ws_route(SOCKET s, const char *method, const char *path, const char *body, size_t len)
{
    InterlockedIncrement(&g_ws_requests);
    if (!strcmp(method, "POST") && !strcmp(path, "/workshop/heads")) {
        int signed_ = g_stub.head && strstr(g_stub.head, "X-SP-Timestamp: 1767225600\r\n") && strstr(g_stub.head, "X-Publisher-Signature: ");
        if (!signed_ || len != 21 || memcmp(body, "{\"mods\":[\"abcd1234\"]}", 21)) { stub_json(s, 400, "{\"error\":\"bad heads\"}"); return 1; }
        stub_json(s, 200, "{\"abcd1234\":{\"state\":\"missing\"}}");
        return 1;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/account/subscriptions")) {
        stub_json(s, 403, "{\"error\":\"link_required\",\"message\":\"Link this computer to an account first.\"}");
        return 1;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/workshop/big-error")) {
        /* > 64 KiB 409 error response: must not wrap cap_bytes + 1 -> realloc(buf, 0) double-free. */
        size_t pad = 90000;
        char *big = (char *)malloc(pad + 128);
        if (big) {
            size_t o = (size_t)snprintf(big, pad + 128, "{\"error\":\"large 409 body\",\"pad\":\"");
            memset(big + o, 'a', pad);
            o += pad;
            memcpy(big + o, "\"}", 3);
            stub_send_ex(s, 409, "application/json", big, o + 2, 0);
            free(big);
        }
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/workshop/big-media")) {
        /* Drain the rest of the large upload body since mod_store_stub.h buffers only 16 KiB. */
        const char *cl = g_stub.head ? strstr(g_stub.head, "Content-Length:") : NULL;
        size_t want = cl ? (size_t)strtoul(cl + 15, NULL, 10) : 0, rem = want > len ? want - len : 0;
        char sink[4096];
        while (rem) {
            int got = recv(s, sink, (int)(rem > sizeof sink ? sizeof sink : rem), 0);
            if (got <= 0) break;
            rem -= (size_t)got;
        }
        stub_json(s, 201, "{\"ok\":true}");
        return 1;
    }
    if (!strcmp(method, "PUT") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/archive")) {
        int signed_ = g_stub.head && strstr(g_stub.head, "X-Publisher-Signature: ") != NULL;
        const char *cl = g_stub.head ? strstr(g_stub.head, "Content-Length:") : NULL;
        size_t want = cl ? (size_t)strtoul(cl + 15, NULL, 10) : 0, rem = want > len ? want - len : 0;
        char sink[4096];
        while (rem) {
            int got = recv(s, sink, (int)(rem > sizeof sink ? sizeof sink : rem), 0);
            if (got <= 0) break;
            rem -= (size_t)got;
        }
        if (!signed_) { stub_json(s, 401, "{\"error\":\"unsigned archive\"}"); return 1; }
        stub_json(s, 200, "{\"held\":true}");
        return 1;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/mods/units/begin")) {
        int signed_ = g_stub.head && strstr(g_stub.head, "X-Publisher-Signature: ");
        if (!signed_ || !strstr(body, "\"units\":[")) { stub_json(s, 400, "{\"error\":\"bad batch begin\"}"); return 1; }
        if (strstr(body, "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff")) {
            stub_json(s, 404, "{\"error\":\"Not found\"}");
            return 1;
        }
        stub_json(s, 200,
                  "{\"units\":{"
                  "\"1111111111111111111111111111111111111111111111111111111111111111\":{\"held\":true,\"missing\":[]},"
                  "\"2222222222222222222222222222222222222222222222222222222222222222\":{\"held\":false,\"missing\":[\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"]},"
                  "\"3333333333333333333333333333333333333333333333333333333333333333\":{\"removed\":true,\"why\":\"taken down\"},"
                  "\"4444444444444444444444444444444444444444444444444444444444444444\":{\"refused\":true,\"why\":\"bad manifest\"}"
                  "}}");
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/mods/unit/", 11) && strstr(path, "/manifest")) {
        static const char fast_manifest[] = "{\"files\":[],\"format\":2,\"fast\":1}";
        char fhash[MODNET_HASH_HEX + 1];
        sh_mb_sha256_hex(fast_manifest, sizeof fast_manifest - 1, fhash);
        if (strncmp(path + 11, fhash, MODNET_HASH_HEX) == 0) {
            stub_send_ex(s, 200, "application/json", fast_manifest, sizeof fast_manifest - 1, 0);
            return 1;
        }
        if (strncmp(path + 11, "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", MODNET_HASH_HEX) == 0) {
            stub_send_ex(s, 200, "application/json", fast_manifest, sizeof fast_manifest - 1, 0);
            return 1;
        }
        stub_json(s, 404, "{\"error\":\"That unit is not in the mod store.\"}");
        return 1;
    }
    if (!strcmp(method, "GET") && !strncmp(path, "/workshop/mods/", 15)) {
        stub_json(s, 200, "{\"id\":\"abcd1234\",\"name\":\"Demons\",\"state\":\"listed\"}");
        return 1;
    }
    return 0;
}

static void zip_range_reply(SOCKET s, const char *headers)
{
    const char *range = strstr(headers, "Range: bytes=");
    int a = 0, b = 0;
    char head[256];
    if (!range || sscanf_s(range, "Range: bytes=%d-%d", &a, &b) != 2 || a < 0 || b < a || (size_t)a >= g_zip_len) {
        stub_json(s, 416, "{}");
        return;
    }
    if ((size_t)b >= g_zip_len) b = (int)g_zip_len - 1;
    snprintf(head, sizeof head, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %d-%d/%d\r\nContent-Length: %d\r\n"
             "Connection: close\r\n\r\n", a, b, (int)g_zip_len, b - a + 1);
    send(s, head, (int)strlen(head), 0);
    send(s, (const char *)g_zip + a, b - a + 1, 0);
}

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, unsigned long v) { put16(p, (unsigned)(v & 0xffff)); put16(p + 2, (unsigned)(v >> 16)); }

static long long fixed_clock(void) { return 1767225600; }

static volatile LONG g_bg_now, g_bg_max, g_bg_done_calls;

static int bg_sleep_body(void *ctx, const modnet_io *io)
{
    LONG now = InterlockedIncrement(&g_bg_now), seen;
    (void)ctx;
    while ((seen = g_bg_max) < now && InterlockedCompareExchange(&g_bg_max, now, seen) != seen) {}
    CHECK(modnet_on_bg_lane());
    Sleep(80);
    InterlockedDecrement(&g_bg_now);
    return io && io->cancel ? MODNET_OK : MODNET_E_ARG;
}

static int bg_request_body(void *ctx, const modnet_io *io)
{
    char *resp = NULL;
    modnet_result r;
    int code = modnet_json("GET", "/workshop/mods/abcd1234", NULL, 0, NULL, 5000, &resp, NULL, io, &r);
    (void)ctx;
    free(resp);
    return code;
}

static void bg_done(void *ctx, int result)
{
    (void)ctx;
    (void)result;
    InterlockedIncrement(&g_bg_done_calls);
}

static void test_workshop_transport(void)
{
    char *resp = NULL;
    size_t rlen = 0;
    modnet_result r;
    modnet_signer signer = { t_sign, NULL };
    int code;
    g_stub.route = ws_route;
    modnet_set_clock(fixed_clock);
    g_sig.n = 0;
    code = modnet_json("POST", "/workshop/heads", "{\"mods\":[\"abcd1234\"]}", 21, &signer, 5000, &resp, &rlen, NULL, &r);
    CHECK(code == MODNET_OK && r.status == 200 && resp && strstr(resp, "\"missing\"") && rlen == strlen(resp));
    CHECK(g_sig.n == 1 && !strcmp(g_sig.ts[0], "1767225600") && !strcmp(g_sig.route[0], "/workshop/heads") &&
          !strcmp(g_sig.method[0], "POST"));
    free(resp); resp = NULL;
    /* a signed GET signs its path with the query, and the empty body */
    g_sig.n = 0;
    (void)modnet_json("GET", "/workshop/mods?q=demons&cursor=x", NULL, 0, &signer, 5000, &resp, NULL, NULL, &r);
    CHECK(g_sig.n == 1 && !strcmp(g_sig.route[0], "/workshop/mods?q=demons&cursor=x") &&
          !strcmp(g_sig.sha[0], "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    free(resp); resp = NULL;
    /* a refusal is the status's code with the store's sentence */
    code = modnet_json("GET", "/account/subscriptions", NULL, 0, &signer, 5000, &resp, NULL, NULL, &r);
    CHECK(code == MODNET_E_FORBIDDEN && r.status == 403 && !resp);
    /* a > 64 KiB HTTP error response must parse cleanly without double-free */
    code = modnet_json("GET", "/workshop/big-error", NULL, 0, NULL, 5000, &resp, NULL, NULL, &r);
    CHECK(code == MODNET_E_CONFLICT && r.status == 409 && !resp && r.message && strstr(r.message, "large 409 body"));
    /* modnet_post_bytes reports incremental upload byte progress across 512 KiB chunks */
    {
        size_t mlen = 1200000;
        unsigned char *media = (unsigned char *)malloc(mlen);
        modnet_io mio = { NULL, progress, NULL };
        if (media) {
            memset(media, 0x42, mlen);
            g_pr_calls = 0;
            g_pr_done = g_pr_total = 0;
            code = modnet_post_bytes("/workshop/big-media", "image/png", media, mlen, &signer, 5000, &resp, &rlen, &mio, &r);
            CHECK(code == MODNET_OK && r.status == 201 && g_pr_calls >= 3 && g_pr_done == mlen && g_pr_total == mlen);
            free(resp); resp = NULL;
            free(media);
        }
    }
    /* GET /mods/unit/<hash>/manifest fast path, hash verification, and 404 store-miss short-circuit */
    {
        static const char fast_manifest[] = "{\"files\":[],\"format\":2,\"fast\":1}";
        char fhash[MODNET_HASH_HEX + 1], *m = NULL;
        size_t mlen = 0, fn = sizeof fast_manifest - 1;
        LONG before_reqs;
        sh_mb_sha256_hex(fast_manifest, fn, fhash);
        before_reqs = g_ws_requests;
        code = modnet_get_unit_manifest(fhash, &m, &mlen, NULL, &r);
        CHECK(code == MODNET_OK && m && mlen == fn && !memcmp(m, fast_manifest, fn));
        CHECK(g_ws_requests == before_reqs + 1);   /* single GET /manifest, zero /archive Range fallback */
        free(m); m = NULL;
        /* mismatched manifest bytes from /manifest are rejected as MODNET_E_HASH */
        code = modnet_get_unit_manifest("eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", &m, &mlen, NULL, &r);
        CHECK(code == MODNET_E_HASH && !m);
        /* explicit store 404 ("That unit is not in the mod store.") short-circuits without hitting /archive */
        before_reqs = g_ws_requests;
        code = modnet_get_unit_manifest("dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd", &m, &mlen, NULL, &r);
        CHECK(code == MODNET_E_NOT_FOUND && !m && g_ws_requests == before_reqs + 1);
    }
    /* POST /mods/units/begin batch planning and 404 fallback detection */
    {
        modnet_begin_item bin[4] = {
            { "1111111111111111111111111111111111111111111111111111111111111111", "{\"format\":2,\"files\":[]}" },
            { "2222222222222222222222222222222222222222222222222222222222222222", "{\"format\":2,\"files\":[]}" },
            { "3333333333333333333333333333333333333333333333333333333333333333", "{\"format\":2,\"files\":[]}" },
            { "4444444444444444444444444444444444444444444444444444444444444444", "{\"format\":2,\"files\":[]}" }
        };
        modnet_begin_item unimp[1] = {
            { "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "{\"format\":2,\"files\":[]}" }
        };
        modnet_begin_unit_out bout[4];
        memset(bout, 0, sizeof bout);
        code = modnet_begin_units(bin, 4, &signer, bout, NULL, &r);
        CHECK(code == MODNET_OK);
        CHECK(bout[0].held == 1 && bout[0].nmissing == 0 && !bout[0].removed && !bout[0].refused);
        CHECK(bout[1].held == 0 && bout[1].nmissing == 1 &&
              !strcmp(bout[1].missing[0], "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
        CHECK(bout[2].removed == 1 && bout[2].why && strstr(bout[2].why, "taken down"));
        CHECK(bout[3].refused == 1 && bout[3].why && strstr(bout[3].why, "bad manifest"));
        modnet_begin_units_free(bout, 4);
        CHECK(modnet_begin_units(unimp, 1, &signer, bout, NULL, &r) == MODNET_E_NOT_FOUND);
    }
    /* PUT /mods/unit/<hash>/archive from in-memory buffer reports byte progress */
    {
        size_t zlen = 1100000;
        unsigned char *zbuf = (unsigned char *)malloc(zlen);
        char zsha[MODNET_HASH_HEX + 1];
        int stored = 0;
        modnet_io mio = { NULL, progress, NULL };
        if (zbuf) {
            memset(zbuf, 0x5A, zlen);
            sh_mb_sha256_hex(zbuf, zlen, zsha);
            g_pr_calls = 0;
            g_pr_done = g_pr_total = 0;
            code = modnet_put_unit_archive_bytes("2222222222222222222222222222222222222222222222222222222222222222",
                                                 zbuf, zlen, zsha, &signer, &stored, &mio, &r);
            CHECK(code == MODNET_OK && stored == 1 && g_pr_calls >= 3 && g_pr_done == zlen && g_pr_total == zlen);
            free(zbuf);
        }
    }
    CHECK(modnet_json("PATCH", "/workshop/heads", NULL, 0, NULL, 0, &resp, NULL, NULL, &r) == MODNET_E_ARG);
    CHECK(modnet_json("GET", "/x", "a", 1, NULL, 0, &resp, NULL, NULL, &r) == MODNET_E_ARG);
    modnet_set_clock(NULL);
    CHECK(modnet_unix_now() > 1700000000);

    /* ---- the manifest of a unit: two ranges of its archive, checked against the unit's hash ---- */
    {
        static const char manifest[] = "{\"files\":[],\"format\":2}";
        char hash[MODNET_HASH_HEX + 1], *m = NULL;
        size_t mlen = 0, n = sizeof manifest - 1;
        memset(g_zip, 0, sizeof g_zip);
        put32(g_zip, 0x04034b50ul);
        put16(g_zip + 4, 20);
        put32(g_zip + 18, (unsigned long)n);
        put32(g_zip + 22, (unsigned long)n);
        put16(g_zip + 26, 9);
        memcpy(g_zip + 30, "unit.json", 9);
        memcpy(g_zip + 39, manifest, n);
        memcpy(g_zip + 39 + n, "PK\x01\x02trailing", 12);
        g_zip_len = 39 + n + 12;
        sh_mb_sha256_hex(manifest, n, hash);
        g_stub.stream = zip_range_reply;
        g_stub.route = NULL;
        CHECK(modnet_get_unit_manifest(hash, &m, &mlen, NULL, &r) == MODNET_OK && m && mlen == n && !memcmp(m, manifest, n));
        free(m); m = NULL;
        CHECK(strstr(g_stub.last_get, "/mods/unit/") && strstr(g_stub.last_get, "/archive"));
        /* another unit's bytes are refused */
        CHECK(modnet_get_unit_manifest("1111111111111111111111111111111111111111111111111111111111111111", &m, &mlen, NULL, &r) == MODNET_E_HASH && !m);
        /* an archive that does not begin with unit.json is refused */
        g_zip[30] = 'x';
        CHECK(modnet_get_unit_manifest(hash, &m, &mlen, NULL, &r) == MODNET_E_PROTOCOL && !m);
        g_stub.stream = NULL;
    }

    /* ---- the background lane: two at a time, and every request waits while the foreground has work ---- */
    g_stub.route = ws_route;
    {
        int i;
        g_bg_max = 0;
        g_bg_done_calls = 0;
        for (i = 0; i < 5; i++) CHECK(modnet_bg_submit("sleep", bg_sleep_body, bg_done, NULL));
        CHECK(modnet_bg_wait(10000));
        CHECK(g_bg_done_calls == 5 && g_bg_max >= 1 && g_bg_max <= MODNET_BG_LANES);
        CHECK(!modnet_bg_busy());
    }
    {
        unsigned before = modnet_bg_yields();
        LONG asked;
        /* a foreground job about to start: the background request waits, then goes */
        modnet_foreground_want(1);
        asked = g_ws_requests;
        g_bg_done_calls = 0;
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        Sleep(200);
        CHECK(g_ws_requests == asked && g_bg_done_calls == 0 && modnet_bg_busy() == 1);
        CHECK(modnet_bg_yields() == before + 1);
        modnet_foreground_want(-1);
        CHECK(modnet_bg_wait(5000) && g_ws_requests == asked + 1 && g_bg_done_calls == 1);
        /* a running foreground job does the same */
        CHECK(modnet_job_start("fg", job_body, NULL, NULL, NULL, NULL) == 1);
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        Sleep(200);
        CHECK(g_ws_requests == asked + 1 && modnet_bg_busy() == 1);
        CHECK(modnet_job_cancel() == 1 && modnet_job_wait(5000));
        CHECK(modnet_bg_wait(5000) && g_ws_requests == asked + 2 && g_bg_done_calls == 2);
        /* a cancelled lane stops a waiting request */
        modnet_foreground_want(1);
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        Sleep(100);
        modnet_bg_cancel();
        CHECK(modnet_bg_wait(5000) && g_ws_requests == asked + 2 && g_bg_done_calls == 3);
        modnet_foreground_want(-1);
        /* the lane runs again after a cancel */
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        CHECK(modnet_bg_wait(5000) && g_ws_requests == asked + 3 && g_bg_done_calls == 4);
        /* a job submitted while a cancelled one is still returning runs: the cancel was the earlier job's alone */
        modnet_foreground_want(1);
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        Sleep(100);
        modnet_bg_cancel();
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        modnet_foreground_want(-1);
        CHECK(modnet_bg_wait(5000) && g_ws_requests == asked + 4 && g_bg_done_calls == 6);
        /* a queued job a cancel drops is answered without running */
        modnet_foreground_want(1);
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        CHECK(modnet_bg_submit("request", bg_request_body, bg_done, NULL));
        Sleep(100);
        modnet_bg_cancel();
        modnet_foreground_want(-1);
        CHECK(modnet_bg_wait(5000) && g_ws_requests == asked + 4 && g_bg_done_calls == 9);
        /* the foreground never waits for the background */
        CHECK(!modnet_on_bg_lane());
    }
    g_stub.route = NULL;
}

int main(int argc, char **argv)
{
    char url[64], tmp[MAX_PATH];
    modnet_result r;
    int code;

    /* A publishing key that cannot be used is its own code: not the store's address, not the store being away. */
    CHECK(MODNET_E_KEY < MODNET_E_RETIRED && MODNET_E_KEY != MODNET_E_CONFIG);
    CHECK(!modnet_transient(MODNET_E_KEY) && !modnet_unreachable(MODNET_E_KEY));
    CHECK(strcmp(modnet_code_text(MODNET_E_KEY), "error") != 0 && strstr(modnet_code_text(MODNET_E_KEY), "key") != NULL);
    CHECK(stub_start() > 0);
    stub_url(url, sizeof url);
    CHECK(mt_temp_dir("modnet", tmp, sizeof tmp));

    /* ---- base URL rules ---- */
    CHECK(!modnet_set_base_url("http://example.com"));
    CHECK(!modnet_set_base_url("ftp://127.0.0.1/"));
    CHECK(!modnet_set_base_url("https://store.test/x?y=1"));
    CHECK(modnet_set_base_url("https://store.test/base/"));
    {
        char *base = modnet_base_url();
        CHECK(base && strcmp(base, "https://store.test/base/") == 0);
        free(base);
        CHECK(modnet_set_base_url(NULL));
        /* No settings service in this test: the documented default applies. */
        base = modnet_base_url();
        CHECK(base && strcmp(base, MODNET_DEFAULT_STORE) == 0);
        free(base);
    }
    CHECK(modnet_set_base_url(url));

    test_bulk_download(tmp);
    if (argc == 2 && !strcmp(argv[1], "--bulk")) goto done;
    test_resume_progress(tmp);
    test_stalled_download(tmp, 0);
    if (argc == 2 && !strcmp(argv[1], "--idle-timeout")) test_stalled_download(tmp, 1);
    if (argc == 2 && !strcmp(argv[1], "--slow-progress")) test_slow_progress(tmp);

    /* ---- a unit's archive: one request, every file, or the files a mask names as ?want=<base64url> ---- */
    {
        static const unsigned char mask[2] = { 0x05, 0x80 };   /* files 0, 2 and 15 */
        static const char unit[] = "abababababababababababababababababababababababababababababababab";
        char out[MAX_PATH * 2];
        _snprintf_s(out, sizeof out, _TRUNCATE, "%s\\unit-archive.zip", tmp);
        (void)modnet_get_unit_archive(unit, mask, sizeof mask, out, 0, NULL, &r);
        CHECK(!strcmp(g_stub.last_get, "/mods/unit/" "abababababababababababababababababababababababababababababababab" "/archive?want=BYA"));
        (void)modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(!strcmp(g_stub.last_get, "/mods/unit/abababababababababababababababababababababababababababababababab/archive"));
        CHECK(modnet_get_unit_archive(unit, NULL, 3, out, 0, NULL, &r) == MODNET_E_ARG);   /* a length with no mask */
        DeleteFileA(out);
    }

    /* ---- argument rules ---- */
    CHECK(modnet_valid_ref("item-41"));
    CHECK(modnet_valid_ref("export:My Map (2)"));
    CHECK(!modnet_valid_ref(""));
    CHECK(!modnet_valid_ref("tab\tref"));
    {
        /* A ref of any length is carried whole; the store refuses what it cannot keep. */
        static char longref[2001];
        memset(longref, 'r', 2000);
        CHECK(modnet_valid_ref(longref));
    }
    CHECK(modnet_valid_ref("0123456789012345678901234567890123456789012345678901234567890123"));    /* 64 */
    CHECK(!modnet_valid_hash("ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789"));
    /* ---- a store address is any length: it is kept and used whole ---- */
    {
        static const char unit[] = "abababababababababababababababababababababababababababababababab";
        char out[MAX_PATH * 2];
        size_t n = strlen(url);
        char *longer = (char *)malloc(n + 6002), *base;
        CHECK(longer != NULL);
        memcpy(longer, url, n);
        longer[n] = '/';
        memset(longer + n + 1, 'p', 6000);
        longer[n + 6001] = 0;
        CHECK(modnet_set_base_url(longer));
        base = modnet_base_url();
        CHECK(base && strcmp(base, longer) == 0);
        free(base);
        _snprintf_s(out, sizeof out, _TRUNCATE, "%s\\unit-long.zip", tmp);
        code = modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(code != MODNET_E_CONFIG && code != MODNET_E_ARG && r.status != 0);   /* the request reached the store */
        free(longer);
    }
    CHECK(modnet_set_base_url(url));

    /* ---- injected failures, through a unit's archive ---- */
    {
        static const char unit[] = "abababababababababababababababababababababababababababababababab";
        char out[MAX_PATH * 2];
        _snprintf_s(out, sizeof out, _TRUNCATE, "%s\\unit-fail.zip", tmp);
        code = modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(code == MODNET_E_NOT_FOUND && r.status == 404);   /* the stub holds nothing */
        stub_fail_next("GET /mods/unit/", 503);
        code = modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(code == MODNET_E_UNAVAILABLE && modnet_transient(code) && modnet_unreachable(code));
        CHECK(strstr(r.message, "injected failure 503") != NULL);
        stub_fail_next("GET /mods/unit/", 451);
        code = modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(code == MODNET_E_BLOCKED && !modnet_transient(code) && !modnet_unreachable(code));
        stub_fail_next("GET /mods/unit/", 429);
        code = modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(code == MODNET_E_RATE && modnet_transient(code));
        stub_fail_next("GET /mods/unit/", 416);
        CHECK(modnet_get_unit_archive(unit, NULL, 0, out, 1, NULL, &r) == MODNET_OK && r.status == 416);
        stub_fail_next("GET /mods/unit/", 416);
        CHECK(modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r) != MODNET_OK && r.status == 416);
        {
            /* Cancelled before the request is made. */
            volatile long cancel = 1;
            modnet_io io = { &cancel, NULL, NULL };
            int before = g_stub.requests;
            CHECK(modnet_get_unit_archive(unit, NULL, 0, out, 0, &io, &r) == MODNET_E_CANCELLED);
            CHECK(g_stub.requests == before);
        }

        /* ---- a refused connection ---- */
        CHECK(modnet_set_base_url("http://127.0.0.1:1"));
        code = modnet_get_unit_archive(unit, NULL, 0, out, 0, NULL, &r);
        CHECK(code == MODNET_E_NET || code == MODNET_E_TIMEOUT);
        CHECK(modnet_transient(code) && modnet_unreachable(code) && r.status == 0);
        CHECK(modnet_set_base_url(url));
    }

    /* ---- Claim First's store calls ---- */
    {
        modnet_signer signer = { t_sign, NULL };
        long long rev = 0;
        char (*removed)[MODNET_HASH_HEX + 1] = NULL;
        size_t nremoved = 0;
        const char *units[1] = { "1111111111111111111111111111111111111111111111111111111111111111" };
        const char *secret = "abababababababababababababababababababababababababababababababab";
        g_stub.route = cf_route;
        /* 403 quota is its own code with the store's numbers or sentence; never transient, never a rate */
        g_claim_mode = 1;
        code = modnet_map_claim("item-q", units, 1, secret, 1, &signer, &rev, &removed, &nremoved, NULL, &r);
        CHECK(code == MODNET_E_QUOTA && r.status == 403 && r.quota_used == 1048576000ull && r.quota_limit == 1073741824ull);
        CHECK(r.message && strstr(r.message, "1000 MB of the 1024 MB") != NULL);
        CHECK(!modnet_transient(code) && !modnet_unreachable(code));
        g_claim_mode = 2;
        code = modnet_map_claim("item-q", units, 1, secret, 1, &signer, &rev, &removed, &nremoved, NULL, &r);
        CHECK(code == MODNET_E_QUOTA && r.message && !strcmp(r.message, "Your publishing key holds 1 GB of 1 GB."));
        /* 429 is the rate: transient, retried after its wait */
        g_claim_mode = 3;
        code = modnet_map_claim("item-q", units, 1, secret, 1, &signer, &rev, &removed, &nremoved, NULL, &r);
        CHECK(code == MODNET_E_RATE && modnet_transient(code));
        /* any other 403 stays a forbidden claim */
        g_claim_mode = 4;
        code = modnet_map_claim("item-q", units, 1, secret, 1, &signer, &rev, &removed, &nremoved, NULL, &r);
        CHECK(code == MODNET_E_FORBIDDEN);
        g_claim_mode = 0;
        CHECK(strcmp(modnet_code_text(MODNET_E_QUOTA), "error") != 0 && strcmp(modnet_code_text(MODNET_E_LOCAL), "error") != 0);

        /* the claim read: signed over the path and the empty body, the secret in its header, the ref escaped */
        {
            modnet_claim_info info;
            char digest[MODNET_HASH_HEX + 1];
            const char *both[2] = { "1111111111111111111111111111111111111111111111111111111111111111",
                                    "2222222222222222222222222222222222222222222222222222222222222222" };
            const char *again[3] = { both[1], both[0], both[1] };
            g_sig.n = 0;
            g_read_mode = 1;
            code = modnet_map_claim_read("pending:0123abcd", secret, &signer, &info, NULL, &r);
            CHECK(code == MODNET_OK && info.rev == 4 && info.active && info.has_units && info.nunits == 2);
            CHECK(g_sig.n == 1 && !strcmp(g_sig.method[0], "GET") &&
                  !strcmp(g_sig.route[0], "/mods/map/claim?ref=pending%3A0123abcd") &&
                  !strcmp(g_sig.sha[0], "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
            /* the digest is the sorted distinct set joined by LF without trailing LF, whatever the order and repeats */
            {
                char expect1[MODNET_HASH_HEX + 1], expect2[MODNET_HASH_HEX + 1];
                char joined[MODNET_HASH_HEX * 2 + 2];
                sh_mb_sha256_hex(both[0], MODNET_HASH_HEX, expect1);
                _snprintf_s(joined, sizeof joined, _TRUNCATE, "%s\n%s", both[0], both[1]);
                sh_mb_sha256_hex(joined, strlen(joined), expect2);
                CHECK(modnet_units_digest(both, 1, digest) && !strcmp(digest, expect1));
                CHECK(modnet_units_digest(both, 2, digest) && !strcmp(digest, expect2) && !strcmp(digest, info.digest));
                CHECK(modnet_units_digest(again, 3, digest) && !strcmp(digest, info.digest));
            }
            modnet_claim_info_free(&info);
            g_read_mode = 2;
            code = modnet_map_claim_read("pending:0123abcd", secret, &signer, &info, NULL, &r);
            CHECK(code == MODNET_OK && info.rev == 7 && !info.active && !info.has_units &&
                  !strcmp(info.digest, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
            CHECK(modnet_units_digest(NULL, 0, digest) && !strcmp(digest, info.digest));
            modnet_claim_info_free(&info);
            g_read_mode = 3;
            CHECK(modnet_map_claim_read("pending:0123abcd", secret, &signer, &info, NULL, &r) == MODNET_E_NOT_FOUND);
            g_read_mode = 4;
            CHECK(modnet_map_claim_read("pending:0123abcd", secret, &signer, &info, NULL, &r) == MODNET_E_PROTOCOL);
            CHECK(modnet_map_claim_read("pending:0123abcd", "short", &signer, &info, NULL, &r) == MODNET_E_ARG);
            CHECK(!strstr(g_log, secret));   /* the secret is never logged */
        }

        /* every part of a multipart upload is signed over its own bytes (defect 6) */
        {
            char path[MAX_PATH * 2], sha[MODNET_HASH_HEX + 1], p1[MODNET_HASH_HEX + 1], p3[MODNET_HASH_HEX + 1];
            const char *bytes = "abcdefghij";   /* parts of 4: "abcd" "efgh" "ij"; the store has part 2 */
            FILE *f;
            _snprintf_s(path, sizeof path, _TRUNCATE, "%s\\parts.bin", tmp);
            CHECK(fopen_s(&f, path, "wb") == 0 && f);
            if (f) { fwrite(bytes, 1, 10, f); fclose(f); }
            sh_mb_sha256_hex(bytes, 10, sha);
            sh_mb_sha256_hex(bytes, 4, p1);
            sh_mb_sha256_hex(bytes + 8, 2, p3);
            g_sig.n = 0;
            g_puts = 0;
            code = modnet_put_blob(sha, path, 10, &signer, NULL, &r);
            CHECK(code == MODNET_OK && g_puts == 2 && r.parts == 2);
            CHECK(g_sig.n == 4 && !strcmp(g_sig.method[1], "PUT") && !strcmp(g_sig.method[2], "PUT"));
            CHECK(strstr(g_sig.route[1], "/parts/1") && !strcmp(g_sig.sha[1], p1));
            CHECK(strstr(g_sig.route[2], "/parts/3") && !strcmp(g_sig.sha[2], p3));
            CHECK(strstr(g_put_heads[0], "X-Publisher-Signature: ") && strstr(g_put_heads[0], p1) &&
                  strstr(g_put_heads[0], "X-Blob-Size: 10"));
            CHECK(strstr(g_put_heads[1], p3) != NULL);
            /* no signer: no part is sent unsigned */
            g_puts = 0;
            CHECK(modnet_put_blob(sha, path, 10, NULL, NULL, &r) != MODNET_OK && g_puts == 0);
        }
        g_stub.route = NULL;
    }

    test_workshop_transport();

    /* ---- the job helper ---- */
    CHECK(modnet_job_start("slow", job_body, job_done, job_progress, NULL, NULL) == 1);
    CHECK(modnet_job_start("second", quick_body, NULL, NULL, NULL, NULL) == 0);   /* one at a time */
    {
        char name[64];
        CHECK(modnet_job_busy(name, sizeof name) && strcmp(name, "slow") == 0);
    }
    Sleep(50);
    CHECK(modnet_job_cancel() == 1);
    CHECK(modnet_job_wait(5000));
    CHECK(g_job_ran == 1 && g_job_progress_calls >= 1 && g_job_done_result == MODNET_E_CANCELLED);
    CHECK(!modnet_job_busy(NULL, 0));
    CHECK(modnet_job_start("again", quick_body, job_done, NULL, NULL, NULL) == 1);
    CHECK(modnet_job_wait(5000) && g_job_done_result == 7);
    CHECK(modnet_job_cancel() == 0);

done:
    modnet_shutdown();
    stub_stop();
    mt_remove_tree(tmp);
    printf("modnet_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
