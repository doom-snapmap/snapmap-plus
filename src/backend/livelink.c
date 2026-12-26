/* livelink.c -- see livelink.h. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "livelink.h"
#include "mp_json.h"

#ifndef SH_LIVELINK_PURE
#include "backend_log.h"
#include "host_image.h"
#include "process_heap_scope.h"
#include "modbundle.h"
#include "modlibrary.h"
#include "modstock.h"
#include "modserve.h"
#include "modscope.h"
#include "modvt.h"
#include "modsound.h"
#include "script/script_hooks.h"
#include "script/script_runtime.h"
#endif

#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif

#define LL_PIPE_BUF_BYTES 65536u
#define LL_LINE_MAX_BYTES 65536u
#define LL_DEFAULT_WAIT_MS 5000u

enum {
    LL_SLOT_IDLE    = 0,
    LL_SLOT_PENDING = 1,
    LL_SLOT_RUNNING = 2,
    LL_SLOT_DONE    = 3
};

typedef struct ll_slot {
    volatile LONG       state;
    sh_livelink_request req;
    void               *prepared;
    int                 ok;
    double              elapsed_ms;
    char                error[256];
} ll_slot;

static SRWLOCK              g_ll_req_lock = SRWLOCK_INIT;
static volatile LONG        g_ll_active = 0;
static HANDLE               g_ll_thread = NULL;
static HANDLE               g_ll_stop_event = NULL;
static HANDLE               g_ll_done_event = NULL;
static wchar_t              g_ll_pipe_name[256];
static char                 g_ll_renderer[8] = "vk";
static unsigned             g_ll_wait_ms = LL_DEFAULT_WAIT_MS;
static sh_livelink_drain_fn g_ll_custom_drain = NULL;
static void                *g_ll_custom_ctx = NULL;
static ll_slot              g_ll_slot;

#ifndef SH_LIVELINK_PURE
static sh_process_heap_api  g_ll_heap;
static int                  g_ll_heap_bound = 0;

static int ll_stock_exists(void *ctx, const char *request)
{
    (void)ctx;
    return sh_modstock_exists(request);
}
#endif

static void ll_json_escape(const char *src, char *dst, size_t dst_cap)
{
    static const char hex[] = "0123456789abcdef";
    size_t w = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    if (!dst || !dst_cap) return;
    while (*p && w + 7 < dst_cap) {
        unsigned char c = *p++;
        if (c == '"' || c == '\\') {
            dst[w++] = '\\';
            dst[w++] = (char)c;
        } else if (c < 0x20) {
            dst[w++] = '\\';
            dst[w++] = 'u';
            dst[w++] = '0';
            dst[w++] = '0';
            dst[w++] = hex[c >> 4];
            dst[w++] = hex[c & 15];
        } else {
            dst[w++] = (char)c;
        }
    }
    dst[w] = '\0';
}

static int ll_format_ok(double elapsed_ms, char *out, size_t cap)
{
    int n = _snprintf_s(out, cap, _TRUNCATE,
                        "{\"ok\":true,\"pid\":%lu,\"elapsed_ms\":%.3f,\"renderer\":\"%s\"}\n",
                        (unsigned long)GetCurrentProcessId(),
                        elapsed_ms < 0.0 ? 0.0 : elapsed_ms,
                        g_ll_renderer);
    return n > 0 ? n : 0;
}

static int ll_format_err(const char *err, char *out, size_t cap)
{
    char esc[384];
    int n;
    ll_json_escape(err && err[0] ? err : "invalid request", esc, sizeof esc);
    n = _snprintf_s(out, cap, _TRUNCATE,
                    "{\"ok\":false,\"pid\":%lu,\"error\":\"%s\",\"renderer\":\"%s\"}\n",
                    (unsigned long)GetCurrentProcessId(), esc, g_ll_renderer);
    return n > 0 ? n : 0;
}

static unsigned ll_domain_bit(const char *s, size_t len)
{
    char tmp[32];
    if (!s || !len || len >= sizeof tmp) return 0;
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    if (!_stricmp(tmp, "all") || !strcmp(tmp, "*")) return SH_LIVELINK_DOM_ALL;
    if (!_stricmp(tmp, "decls") || !_stricmp(tmp, "decl") || !_stricmp(tmp, "resources") ||
        !_stricmp(tmp, "models") || !_stricmp(tmp, "images") || !_stricmp(tmp, "bundles"))
        return SH_LIVELINK_DOM_DECLS;
    if (!_stricmp(tmp, "vt") || !_stricmp(tmp, "materials") || !_stricmp(tmp, "textures"))
        return SH_LIVELINK_DOM_VT;
    if (!_stricmp(tmp, "sound") || !_stricmp(tmp, "sounds") || !_stricmp(tmp, "audio") || !_stricmp(tmp, "banks"))
        return SH_LIVELINK_DOM_SOUND;
    if (!_stricmp(tmp, "scripts") || !_stricmp(tmp, "script") || !_stricmp(tmp, "lua"))
        return SH_LIVELINK_DOM_SCRIPTS;
    if (!_stricmp(tmp, "video") || !_stricmp(tmp, "videos") || !_stricmp(tmp, "bink"))
        return SH_LIVELINK_DOM_VIDEO;
    return 0;
}

/* Parse one JSON request line. Returns:
 *   1 = ping
 *   2 = reload (fills *req)
 *   0 = invalid/unsupported (writes message into err_out) */
static int ll_parse_request(const char *line, size_t len, sh_livelink_request *req,
                            char *err_out, size_t err_cap)
{
    mpj *doc, *op, *mdir, *pstate, *doms;
    memset(req, 0, sizeof *req);
    req->preserve_state = 1;
    req->domains = SH_LIVELINK_DOM_ALL;

    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' || line[len - 1] == ' ' || line[len - 1] == '\t'))
        len--;
    while (len > 0 && (*line == ' ' || *line == '\t')) { line++; len--; }
    if (!len) {
        strncpy_s(err_out, err_cap, "empty request", _TRUNCATE);
        return 0;
    }
    doc = mpj_parse_decoded(line, len, 16);
    if (!doc || doc->type != MPJ_OBJ) {
        mpj_free(doc);
        strncpy_s(err_out, err_cap, "malformed JSON object", _TRUNCATE);
        return 0;
    }
    op = mpj_get(doc, "op");
    if (!op || op->type != MPJ_STR) {
        mpj_free(doc);
        strncpy_s(err_out, err_cap, "missing string op", _TRUNCATE);
        return 0;
    }
    if (mpj_str_is(op, "ping")) {
        mpj_free(doc);
        return 1;
    }
    if (!mpj_str_is(op, "reload")) {
        mpj_free(doc);
        strncpy_s(err_out, err_cap, "unsupported op", _TRUNCATE);
        return 0;
    }
    mdir = mpj_get(doc, "modDir");
    if (mdir) {
        if (mdir->type != MPJ_STR || mdir->len >= sizeof req->mod_dir) {
            mpj_free(doc);
            strncpy_s(err_out, err_cap, "invalid modDir", _TRUNCATE);
            return 0;
        }
        memcpy(req->mod_dir, mdir->text, mdir->len);
        req->mod_dir[mdir->len] = '\0';
    }
    pstate = mpj_get(doc, "preserveState");
    if (pstate) {
        if (pstate->type != MPJ_BOOL) {
            mpj_free(doc);
            strncpy_s(err_out, err_cap, "preserveState must be boolean", _TRUNCATE);
            return 0;
        }
        req->preserve_state = pstate->b ? 1 : 0;
    }
    doms = mpj_get(doc, "domains");
    if (doms) {
        unsigned mask = 0;
        if (doms->type != MPJ_ARR) {
            mpj_free(doc);
            strncpy_s(err_out, err_cap, "domains must be an array", _TRUNCATE);
            return 0;
        }
        for (int i = 0; i < doms->n; ++i) {
            const mpj *it = doms->items[i];
            if (!it || it->type != MPJ_STR) {
                mpj_free(doc);
                strncpy_s(err_out, err_cap, "domain entries must be strings", _TRUNCATE);
                return 0;
            }
            mask |= ll_domain_bit(it->text, it->len);
        }
        req->domains = doms->n == 0 ? SH_LIVELINK_DOM_ALL : mask;
    }
    mpj_free(doc);
    return 2;
}

void sh_livelink_end_frame(void)
{
    LARGE_INTEGER freq, t0, t1;
    int ok = 0;

    if (InterlockedCompareExchange(&g_ll_slot.state, 0, 0) != LL_SLOT_PENDING) return;
    if (InterlockedCompareExchange(&g_ll_slot.state, LL_SLOT_RUNNING, LL_SLOT_PENDING) != LL_SLOT_PENDING)
        return;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    g_ll_slot.error[0] = '\0';

    if (g_ll_custom_drain) {
        ok = g_ll_custom_drain(&g_ll_slot.req, g_ll_custom_ctx, g_ll_slot.error, sizeof g_ll_slot.error);
    } else {
#ifndef SH_LIVELINK_PURE
        sh_process_heap_scope heap = { 0 };
        int in_heap = 0;
        unsigned doms = g_ll_slot.req.domains;

        (void)sh_modvt_quiesce();
        if (g_ll_heap_bound) in_heap = sh_process_heap_enter(&g_ll_heap, &heap);
        __try {
            if (doms != 0) {
                sh_modserve_refresh rf;
                int changed = 0, rc = 0;
                memset(&rf, 0, sizeof rf);
                if (g_ll_slot.prepared) {
                    rc = sh_modserve_index_commit((sh_modserve_prepared *)g_ll_slot.prepared, &changed);
                    g_ll_slot.prepared = NULL;
                    if (rc == -2) rc = sh_modserve_index_rescan();
                } else {
                    rc = sh_modserve_index_rescan();
                }
                if (rc >= 0) {
                    (void)sh_modserve_refresh_after_rescan(&rf);
                    sh_modscope_note_changed();
                }
                if (doms & SH_LIVELINK_DOM_VT) {
                    sh_modvt_request_sync();
                    sh_modvt_livelink_refresh();
                }
                if (doms & SH_LIVELINK_DOM_SOUND) {
                    sh_modsound_before_pass("livelink");
                }
                if (doms & SH_LIVELINK_DOM_SCRIPTS) {
                    if (sh_script_hooks_open()) {
                        (void)sh_script_hooks_reload();
                        if (!g_ll_slot.req.preserve_state) sh_script_module_reload(0);
                    }
                }
            }
            ok = 1;
        } __finally {
            if (in_heap) (void)sh_process_heap_leave(&heap);
        }
#else
        ok = 1;
#endif
    }

    QueryPerformanceCounter(&t1);
    g_ll_slot.elapsed_ms = freq.QuadPart > 0
        ? (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart
        : 0.0;
    g_ll_slot.ok = ok;
    InterlockedExchange(&g_ll_slot.state, LL_SLOT_DONE);
    if (g_ll_done_event) SetEvent(g_ll_done_event);
}

static int ll_execute_reload(const sh_livelink_request *req, double *elapsed_ms, char *err_out, size_t err_cap)
{
    void *prepared = NULL;
    HANDLE waits[2];
    DWORD wr;
    int ok = 0;

#ifndef SH_LIVELINK_PURE
    if (!g_ll_custom_drain && req->domains != 0) {
        sh_mb_resolver resolver;
        sh_ms_sync_stats st;
        memset(&resolver, 0, sizeof resolver);
        memset(&st, 0, sizeof st);
        resolver.stock = ll_stock_exists;
        (void)sh_ms_sync(&resolver, &st);
        prepared = sh_modserve_index_prepare();
    }
#endif

    AcquireSRWLockExclusive(&g_ll_req_lock);
    ResetEvent(g_ll_done_event);
    g_ll_slot.req = *req;
    g_ll_slot.prepared = prepared;
    g_ll_slot.ok = 0;
    g_ll_slot.elapsed_ms = 0.0;
    g_ll_slot.error[0] = '\0';
    InterlockedExchange(&g_ll_slot.state, LL_SLOT_PENDING);

    waits[0] = g_ll_stop_event;
    waits[1] = g_ll_done_event;
    wr = WaitForMultipleObjects(2, waits, FALSE, g_ll_wait_ms);
    if (wr == WAIT_OBJECT_0 + 1 && InterlockedCompareExchange(&g_ll_slot.state, 0, 0) == LL_SLOT_DONE) {
        ok = g_ll_slot.ok;
        *elapsed_ms = g_ll_slot.elapsed_ms;
        if (!ok) strncpy_s(err_out, err_cap, g_ll_slot.error[0] ? g_ll_slot.error : "reload failed", _TRUNCATE);
    } else {
        /* Cancel if EndFrame has not started draining yet; otherwise wait for running EndFrame to finish. */
        if (InterlockedCompareExchange(&g_ll_slot.state, LL_SLOT_IDLE, LL_SLOT_PENDING) == LL_SLOT_PENDING) {
#ifndef SH_LIVELINK_PURE
            if (g_ll_slot.prepared) {
                sh_modserve_index_discard((sh_modserve_prepared *)g_ll_slot.prepared);
                g_ll_slot.prepared = NULL;
            }
#endif
            strncpy_s(err_out, err_cap,
                      wr == WAIT_OBJECT_0 ? "livelink shutting down" : "EndFrame barrier timed out",
                      _TRUNCATE);
        } else {
            (void)WaitForSingleObject(g_ll_done_event, 2000);
            ok = g_ll_slot.ok;
            *elapsed_ms = g_ll_slot.elapsed_ms;
            if (!ok) strncpy_s(err_out, err_cap, g_ll_slot.error[0] ? g_ll_slot.error : "reload failed", _TRUNCATE);
        }
    }
    InterlockedExchange(&g_ll_slot.state, LL_SLOT_IDLE);
    ReleaseSRWLockExclusive(&g_ll_req_lock);
    return ok;
}

static int ll_write_all(HANDLE pipe, HANDLE io_event, const char *buf, size_t len)
{
    size_t sent = 0;
    HANDLE waits[2] = { g_ll_stop_event, io_event };
    while (sent < len) {
        OVERLAPPED ov;
        DWORD chunk = (DWORD)(len - sent), done = 0;
        BOOL ok;
        memset(&ov, 0, sizeof ov);
        ResetEvent(io_event);
        ov.hEvent = io_event;
        ok = WriteFile(pipe, buf + sent, chunk, &done, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return 0;
            if (WaitForMultipleObjects(2, waits, FALSE, 2000) != WAIT_OBJECT_0 + 1) {
                CancelIo(pipe);
                (void)GetOverlappedResult(pipe, &ov, &done, TRUE);
                return 0;
            }
            if (!GetOverlappedResult(pipe, &ov, &done, FALSE)) return 0;
        }
        if (done == 0) return 0;
        sent += done;
    }
    return 1;
}

static void ll_handle_line(HANDLE pipe, HANDLE io_event, const char *line, size_t len)
{
    sh_livelink_request req;
    char err[256], reply[640];
    double elapsed_ms = 0.0;
    int kind, n;

    err[0] = '\0';
    kind = ll_parse_request(line, len, &req, err, sizeof err);
    if (kind == 1) {
        n = ll_format_ok(0.0, reply, sizeof reply);
    } else if (kind == 2) {
        if (ll_execute_reload(&req, &elapsed_ms, err, sizeof err))
            n = ll_format_ok(elapsed_ms, reply, sizeof reply);
        else
            n = ll_format_err(err, reply, sizeof reply);
    } else {
        n = ll_format_err(err, reply, sizeof reply);
    }
    if (n > 0) (void)ll_write_all(pipe, io_event, reply, (size_t)n);
}

static void ll_serve_client(HANDLE pipe, HANDLE io_event)
{
    char *acc = (char *)malloc(LL_LINE_MAX_BYTES + 1);
    char chunk[4096];
    size_t acc_len = 0;
    int overflow = 0;
    HANDLE waits[2] = { g_ll_stop_event, io_event };

    if (!acc) return;
    while (WaitForSingleObject(g_ll_stop_event, 0) != WAIT_OBJECT_0) {
        OVERLAPPED ov;
        DWORD got = 0;
        BOOL ok;
        memset(&ov, 0, sizeof ov);
        ResetEvent(io_event);
        ov.hEvent = io_event;
        ok = ReadFile(pipe, chunk, sizeof chunk, &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED || err == ERROR_HANDLE_EOF) break;
            if (err != ERROR_IO_PENDING) break;
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0 + 1) {
                CancelIo(pipe);
                (void)GetOverlappedResult(pipe, &ov, &got, TRUE);
                break;
            }
            if (!GetOverlappedResult(pipe, &ov, &got, FALSE)) break;
        }
        if (got == 0) break;

        for (DWORD i = 0; i < got; ++i) {
            char c = chunk[i];
            if (c == '\n') {
                if (overflow) {
                    char reply[256];
                    int n = ll_format_err("request exceeds 64 KiB limit", reply, sizeof reply);
                    if (n > 0) (void)ll_write_all(pipe, io_event, reply, (size_t)n);
                } else {
                    acc[acc_len] = '\0';
                    ll_handle_line(pipe, io_event, acc, acc_len);
                }
                acc_len = 0;
                overflow = 0;
            } else if (!overflow) {
                if (acc_len < LL_LINE_MAX_BYTES) acc[acc_len++] = c;
                else overflow = 1;
            }
        }
    }
    free(acc);
}

static DWORD WINAPI ll_pipe_worker(LPVOID param)
{
    HANDLE ready_event = (HANDLE)param;
    HANDLE io_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    int signaled_ready = 0;

    if (!io_event) {
        if (ready_event) SetEvent(ready_event);
        return 0;
    }
    while (WaitForSingleObject(g_ll_stop_event, 0) != WAIT_OBJECT_0) {
        OVERLAPPED ov;
        BOOL connected = FALSE;
        HANDLE waits[2] = { g_ll_stop_event, io_event };

        pipe = CreateNamedPipeW(
            g_ll_pipe_name,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            4,
            LL_PIPE_BUF_BYTES,
            LL_PIPE_BUF_BYTES,
            0,
            NULL);
        if (!signaled_ready) {
            signaled_ready = 1;
            if (pipe == INVALID_HANDLE_VALUE) InterlockedExchange(&g_ll_active, 0);
            if (ready_event) SetEvent(ready_event);
        }
        if (pipe == INVALID_HANDLE_VALUE) break;

        memset(&ov, 0, sizeof ov);
        ResetEvent(io_event);
        ov.hEvent = io_event;
        if (ConnectNamedPipe(pipe, &ov)) {
            connected = TRUE;
        } else {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                } else {
                    CancelIo(pipe);
                    {
                        DWORD dummy = 0;
                        (void)GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    }
                }
            }
        }
        if (connected && WaitForSingleObject(g_ll_stop_event, 0) != WAIT_OBJECT_0) {
            ll_serve_client(pipe, io_event);
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
    }
    CloseHandle(io_event);
    return 0;
}

int sh_livelink_start_custom(const wchar_t *pipe_name, const char *renderer, unsigned wait_ms,
                             sh_livelink_drain_fn drain_fn, void *drain_ctx)
{
    HANDLE ready_event = NULL;
    if (InterlockedCompareExchange(&g_ll_active, 1, 0) != 0) return 1;
    if (!pipe_name || !pipe_name[0] || wcscpy_s(g_ll_pipe_name, sizeof g_ll_pipe_name / sizeof g_ll_pipe_name[0], pipe_name) != 0) {
        InterlockedExchange(&g_ll_active, 0);
        return 0;
    }
    strncpy_s(g_ll_renderer, sizeof g_ll_renderer, (renderer && renderer[0]) ? renderer : "vk", _TRUNCATE);
    g_ll_wait_ms = wait_ms ? wait_ms : LL_DEFAULT_WAIT_MS;
    g_ll_custom_drain = drain_fn;
    g_ll_custom_ctx = drain_ctx;
    memset(&g_ll_slot, 0, sizeof g_ll_slot);

    g_ll_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_ll_done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    ready_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_ll_stop_event || !g_ll_done_event || !ready_event) {
        if (ready_event) CloseHandle(ready_event);
        if (g_ll_done_event) { CloseHandle(g_ll_done_event); g_ll_done_event = NULL; }
        if (g_ll_stop_event) { CloseHandle(g_ll_stop_event); g_ll_stop_event = NULL; }
        InterlockedExchange(&g_ll_active, 0);
        return 0;
    }
    g_ll_thread = CreateThread(NULL, 0, ll_pipe_worker, ready_event, 0, NULL);
    if (!g_ll_thread) {
        CloseHandle(ready_event);
        CloseHandle(g_ll_done_event); g_ll_done_event = NULL;
        CloseHandle(g_ll_stop_event); g_ll_stop_event = NULL;
        InterlockedExchange(&g_ll_active, 0);
        return 0;
    }
    (void)WaitForSingleObject(ready_event, 2000);
    CloseHandle(ready_event);
    if (!InterlockedCompareExchange(&g_ll_active, 0, 0)) {
        WaitForSingleObject(g_ll_thread, 2000);
        CloseHandle(g_ll_thread); g_ll_thread = NULL;
        CloseHandle(g_ll_done_event); g_ll_done_event = NULL;
        CloseHandle(g_ll_stop_event); g_ll_stop_event = NULL;
        g_ll_pipe_name[0] = L'\0';
        return 0;
    }
    return 1;
}

#ifndef SH_LIVELINK_PURE
int sh_livelink_init(const sig_result *results, size_t count, const uint8_t *module_base)
{
    wchar_t pipe_name[256];
    const sh_build_identity *id = sh_host_identity();
    const char *renderer = (id && !id->vulkan) ? "gl" : "vk";
    char line[320];

    g_ll_heap_bound = sh_process_heap_bind(&g_ll_heap, results, count, module_base);
    _snwprintf_s(pipe_name, sizeof pipe_name / sizeof pipe_name[0], _TRUNCATE,
                 L"\\\\.\\pipe\\snapmap-plus-livelink.%lu", (unsigned long)GetCurrentProcessId());
    if (!sh_livelink_start_custom(pipe_name, renderer, LL_DEFAULT_WAIT_MS, NULL, NULL)) {
        backend_log("LIVELINK: named-pipe server could not be started");
        return 0;
    }
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "LIVELINK: listening on \\\\.\\pipe\\snapmap-plus-livelink.%lu (%s, heap=%d)",
                (unsigned long)GetCurrentProcessId(), renderer, g_ll_heap_bound);
    backend_log(line);
    return 1;
}
#endif

void sh_livelink_shutdown(void)
{
    if (!g_ll_thread && !InterlockedCompareExchange(&g_ll_active, 0, 0)) return;
    if (g_ll_stop_event) SetEvent(g_ll_stop_event);
    if (g_ll_done_event) SetEvent(g_ll_done_event);
    if (g_ll_thread) {
        WaitForSingleObject(g_ll_thread, 3000);
        CloseHandle(g_ll_thread);
        g_ll_thread = NULL;
    }
    if (g_ll_done_event) { CloseHandle(g_ll_done_event); g_ll_done_event = NULL; }
    if (g_ll_stop_event) { CloseHandle(g_ll_stop_event); g_ll_stop_event = NULL; }
    g_ll_pipe_name[0] = L'\0';
    g_ll_custom_drain = NULL;
    g_ll_custom_ctx = NULL;
    InterlockedExchange(&g_ll_slot.state, LL_SLOT_IDLE);
    InterlockedExchange(&g_ll_active, 0);
}

const wchar_t *sh_livelink_pipe_name(void)
{
    return InterlockedCompareExchange(&g_ll_active, 0, 0) ? g_ll_pipe_name : L"";
}

int sh_livelink_running(void)
{
    return InterlockedCompareExchange(&g_ll_active, 0, 0) != 0;
}
