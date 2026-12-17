/* modnet.c -- see modnet.h. WinHTTP client for the mod store. */
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

#include "modnet.h"
#include "modbundle.h"
#include "mp_json.h"
#include "text.h"
#include "config.h"
#include "sha256.h"

#pragma comment(lib, "winhttp.lib")

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#ifndef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
#define WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL 133
#endif
#ifndef WINHTTP_PROTOCOL_FLAG_HTTP2
#define WINHTTP_PROTOCOL_FLAG_HTTP2 0x1
#endif
#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_GZIP
#define WINHTTP_DECOMPRESSION_FLAG_GZIP 0x00000001
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_DEFLATE
#define WINHTTP_DECOMPRESSION_FLAG_DEFLATE 0x00000002
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
#define WINHTTP_DECOMPRESSION_FLAG_ALL (WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE)
#endif

/* The release tag the build stamps (build.ps1 -Version), "dev" for a local build; the store counts clients by it and
 * refuses retired ones. */
#ifndef SNAPMAP_PLUS_VERSION
#define SNAPMAP_PLUS_VERSION "dev"
#endif
#define MN_WIDEN2(x)    L##x
#define MN_WIDEN(x)     MN_WIDEN2(x)
#define MN_AGENT        L"snapmap-plus/" MN_WIDEN(SNAPMAP_PLUS_VERSION)
#define MN_CHUNK        (1024u * 1024u)
#define MN_UPLOAD_CHUNK (2u * MN_CHUNK)
#define MN_MAX_CONNS_PER_SERVER 16
#define MN_BLOB_PART_THREADS    4
#define MN_ERROR_BODY   (64u * 1024u)
#define MN_SMALL_BODY   (64u * 1024u)
#define MN_RESOLVE_MS   15000
#define MN_CONNECT_MS   15000
#define MN_SEND_MS      30000
#define MN_RECEIVE_MS   30000
/* Joining an archive's parts: the store reads the whole archive back once to
 * check it before it answers, so the answer waits that long. */
#define MN_COMPLETE_MS  (15u * 60u * 1000u)
#define MN_PART_TRIES   4       /* starts of one upload in parts, each resuming the last */

static SRWLOCK   g_lock = SRWLOCK_INIT;
static SRWLOCK   g_open_lock = SRWLOCK_INIT;
static HINTERNET g_sessions[2];       /* ordinary requests and cancellable file downloads */
static char     *g_override;         /* malloc'd; NULL: the setting */
static wchar_t  *g_host;             /* malloc'd, while a session is open */
static char     *g_session_url;      /* the base URL the pooled session was opened with (malloc'd) */
static INTERNET_PORT g_port;
static int       g_secure;
static wchar_t  *g_prefix;           /* base path without a trailing '/' (malloc'd) */

static double mn_now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* The message of the last call on this thread: the whole sentence, kept
 * until the thread's next call replaces it. */
static __declspec(thread) char *t_mn_message;

static void mn_message(modnet_result *r, char *text)
{
    if (!text) { r->message = modnet_code_text(r->code); return; }
    free(t_mn_message);
    t_mn_message = text;
    r->message = t_mn_message;
}

static int mn_fail(modnet_result *r, int code, const char *fmt, ...)
{
    if (r) {
        r->code = code;
        if (fmt) {
            va_list ap;
            va_start(ap, fmt);
            mn_message(r, sh_vtextf(fmt, ap));
            va_end(ap);
        } else {
            r->message = modnet_code_text(code);
        }
    }
    return code;
}

const char *modnet_code_text(int code)
{
    switch (code) {
    case MODNET_OK:            return "ok";
    case MODNET_E_ARG:         return "bad argument";
    case MODNET_E_NOMEM:       return "out of memory";
    case MODNET_E_CONFIG:      return "the mod store address is not usable";
    case MODNET_E_NET:         return "network error";
    case MODNET_E_TIMEOUT:     return "timed out";
    case MODNET_E_CANCELLED:   return "cancelled";
    case MODNET_E_HTTP:        return "unexpected response";
    case MODNET_E_PROTOCOL:    return "malformed response";
    case MODNET_E_HASH:        return "content did not match its hash";
    case MODNET_E_TOO_LARGE:   return "too large";
    case MODNET_E_NOT_FOUND:   return "not found";
    case MODNET_E_FORBIDDEN:   return "wrong claim secret";
    case MODNET_E_CONFLICT:    return "the store lacks content the request names";
    case MODNET_E_REFUSED:     return "refused by the store";
    case MODNET_E_RATE:        return "rate limited";
    case MODNET_E_BLOCKED:     return "blocked by takedown";
    case MODNET_E_UNAVAILABLE: return "the mod store is unavailable";
    case MODNET_E_GAME:        return "it needs game content this game does not hold";
    case MODNET_E_RETIRED:     return "this version of Snapmap+ is retired by the mod store";
    case MODNET_E_KEY:         return "the publishing key could not be used";
    case MODNET_E_QUOTA:       return "the publishing key's storage quota is used up";
    case MODNET_E_LOCAL:       return "the local claim record could not be written";
    default:                   return "error";
    }
}

int modnet_unreachable(int code)
{
    switch (code) {
    case MODNET_E_CONFIG: case MODNET_E_NET: case MODNET_E_TIMEOUT: case MODNET_E_HTTP: case MODNET_E_PROTOCOL:
    case MODNET_E_RATE: case MODNET_E_UNAVAILABLE:
        return 1;
    default:
        return 0;
    }
}

int modnet_transient(int code)
{
    switch (code) {
    case MODNET_E_NET: case MODNET_E_TIMEOUT: case MODNET_E_CANCELLED: case MODNET_E_HTTP:
    case MODNET_E_PROTOCOL: case MODNET_E_HASH: case MODNET_E_CONFLICT: case MODNET_E_RATE:
    case MODNET_E_UNAVAILABLE: case MODNET_E_NOMEM:
        return 1;
    default:
        return 0;
    }
}

int modnet_valid_hash(const char *s)
{
    int i;
    if (!s) return 0;
    for (i = 0; i < MODNET_HASH_HEX; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return s[MODNET_HASH_HEX] == 0;
}

static int mn_valid_hex(const char *s, size_t n)
{
    size_t i;
    if (!s || strlen(s) != n) return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}

int modnet_valid_ref(const char *ref)
{
    int units, ok = 1;
    const unsigned char *p;
    wchar_t *w;
    if (!ref || !ref[0]) return 0;
    for (p = (const unsigned char *)ref; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return 0;
    units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ref, -1, NULL, 0);
    if (units <= 1 || !(w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)units))) return 0;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ref, -1, w, units) <= 0) ok = 0;
    for (units = 0; ok && w[units]; units++)
        if (w[units] >= 0x80 && w[units] <= 0x9f) ok = 0;   /* C1 controls, as the store refuses */
    free(w);
    return ok;
}

static int mn_is_loopback(const wchar_t *host)
{
    return _wcsicmp(host, L"127.0.0.1") == 0 || _wcsicmp(host, L"localhost") == 0 ||
           _wcsicmp(host, L"[::1]") == 0 || _wcsicmp(host, L"::1") == 0;
}

/* The base URL in effect, given the override (read under the lock). */
static char *mn_url_from(const char *override)
{
    char *url;
    if (override) return _strdup(override);
    url = sh_config_get_text("mods.store");
    if (url && url[0]) return url;
    free(url);
    return _strdup(MODNET_DEFAULT_STORE);
}

char *modnet_base_url(void)
{
    char *url;
    AcquireSRWLockShared(&g_lock);
    url = g_override ? _strdup(g_override) : NULL;
    ReleaseSRWLockShared(&g_lock);
    return url ? url : mn_url_from(NULL);
}

/* Parse a base URL into host, port, scheme and path prefix (each malloc'd).
 * The address is any length; WinHTTP points into it, so nothing is cut. */
static int mn_parse_url(const char *url, wchar_t **host, INTERNET_PORT *port, int *secure, wchar_t **prefix,
                        char *why, size_t why_cap)
{
    wchar_t *wurl = NULL, *whost = NULL, *wpath = NULL;
    URL_COMPONENTS uc;
    size_t n;
    int units, ok = 0;
    *host = *prefix = NULL;
    units = url && url[0] ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, NULL, 0) : 0;
    if (units <= 1 || !(wurl = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)units)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, wurl, units)) {
        strncpy_s(why, why_cap, "the mod store address is empty or not text", _TRUNCATE);
        goto done;
    }
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.dwHostNameLength = (DWORD)-1;   /* point into wurl: no buffer to fit */
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc) || !uc.lpszHostName || !uc.dwHostNameLength) {
        strncpy_s(why, why_cap, "the mod store address is not a URL", _TRUNCATE);
        goto done;
    }
    whost = (wchar_t *)malloc(sizeof(wchar_t) * ((size_t)uc.dwHostNameLength + 1));
    wpath = (wchar_t *)malloc(sizeof(wchar_t) * ((size_t)uc.dwUrlPathLength + 1));
    if (!whost || !wpath) { strncpy_s(why, why_cap, "out of memory", _TRUNCATE); goto done; }
    wmemcpy(whost, uc.lpszHostName, uc.dwHostNameLength);
    whost[uc.dwHostNameLength] = 0;
    if (uc.dwUrlPathLength) wmemcpy(wpath, uc.lpszUrlPath, uc.dwUrlPathLength);
    wpath[uc.dwUrlPathLength] = 0;
    if (uc.nScheme == INTERNET_SCHEME_HTTPS) *secure = 1;
    else if (uc.nScheme == INTERNET_SCHEME_HTTP && mn_is_loopback(whost)) *secure = 0;
    else {
        strncpy_s(why, why_cap, "the mod store address must use https (http only for a loopback test host)", _TRUNCATE);
        goto done;
    }
    if (uc.dwExtraInfoLength || wcschr(wpath, L'?') || wcschr(wpath, L'#')) {
        strncpy_s(why, why_cap, "the mod store address must not carry a query", _TRUNCATE);
        goto done;
    }
    n = wcslen(wpath);
    while (n && wpath[n - 1] == L'/') wpath[--n] = 0;
    *host = whost;
    *prefix = wpath;
    whost = wpath = NULL;
    *port = uc.nPort;
    ok = 1;
done:
    free(wurl);
    free(whost);
    free(wpath);
    return ok;
}

static void mn_close_session_locked(void)
{
    for (int i = 0; i < 2; i++) {
        if (g_sessions[i]) WinHttpCloseHandle(g_sessions[i]);
        g_sessions[i] = NULL;
    }
    free(g_host);
    free(g_prefix);
    free(g_session_url);
    g_host = g_prefix = NULL;
    g_session_url = NULL;
}

int modnet_set_base_url(const char *url)
{
    wchar_t *host = NULL, *prefix = NULL;
    INTERNET_PORT port = 0;
    int secure = 0;
    char why[160], *copy = NULL;
    if (url && url[0]) {
        if (!mn_parse_url(url, &host, &port, &secure, &prefix, why, sizeof why)) return 0;
        free(host);
        free(prefix);
        if (!(copy = _strdup(url))) return 0;
    }
    AcquireSRWLockExclusive(&g_lock);   /* waits for requests in flight */
    mn_close_session_locked();
    free(g_override);
    g_override = copy;
    ReleaseSRWLockExclusive(&g_lock);
    return 1;
}

void modnet_shutdown(void)
{
    /* The background lane's requests stop before their sessions close. */
    modnet_bg_cancel();
    (void)modnet_bg_wait(5000);
    AcquireSRWLockExclusive(&g_lock);
    mn_close_session_locked();
    ReleaseSRWLockExclusive(&g_lock);
}

/* A changed address owns g_lock exclusively. At a stable address g_open_lock serializes lazy creation. */
static int mn_open_session_locked(int stream, char *why, size_t why_cap)
{
    HINTERNET session;
    DWORD protocols, flags = stream ? WINHTTP_FLAG_ASYNC : 0;
    if (g_sessions[stream]) return 1;
    if (!g_session_url) {
        char *url = mn_url_from(g_override);
        if (!url) { strncpy_s(why, why_cap, "out of memory", _TRUNCATE); return 0; }
        if (!mn_parse_url(url, &g_host, &g_port, &g_secure, &g_prefix, why, why_cap)) { free(url); return 0; }
        g_session_url = url;
    }
    if (mn_is_loopback(g_host)) {
        session = WinHttpOpen(MN_AGENT, WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, flags);
    } else {
        /* The system's proxy configuration; the static WinHTTP setting on
         * systems without automatic proxy support. */
        session = WinHttpOpen(MN_AGENT, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, flags);
        if (!session)
            session = WinHttpOpen(MN_AGENT, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, flags);
    }
    if (!session) {
        _snprintf_s(why, why_cap, _TRUNCATE, "the HTTP session could not be opened (error %lu)", GetLastError());
        return 0;
    }
    WinHttpSetTimeouts(session, MN_RESOLVE_MS, MN_CONNECT_MS, MN_SEND_MS, MN_RECEIVE_MS);
    protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    {
        DWORD http2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
        DWORD max_conns = MN_MAX_CONNS_PER_SERVER, rd = MN_CHUNK, wr = MN_UPLOAD_CHUNK;
        (void)WinHttpSetOption(session, WINHTTP_OPTION_READ_BUFFER_SIZE, &rd, sizeof rd);
        (void)WinHttpSetOption(session, WINHTTP_OPTION_WRITE_BUFFER_SIZE, &wr, sizeof wr);
        (void)WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2, sizeof http2);
        (void)WinHttpSetOption(session, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &max_conns, sizeof max_conns);
        (void)WinHttpSetOption(session, WINHTTP_OPTION_MAX_CONNS_PER_1_0_SERVER, &max_conns, sizeof max_conns);
    }
    g_sessions[stream] = session;
    return 1;
}

/* Take the shared lock with an open session. Returns 1 holding the lock. */
static int mn_acquire(int stream, char *why, size_t why_cap)
{
    /* The setting is read on every request, so a changed "mods.store" takes effect at the next request: a session
     * opened for another base URL is dropped (after the requests in flight finish) and reopened. */
    for (;;) {
        char *wanted = modnet_base_url();
        AcquireSRWLockShared(&g_lock);
        if (g_session_url && (!wanted || strcmp(g_session_url, wanted) == 0)) {
            int ok;
            AcquireSRWLockExclusive(&g_open_lock);
            ok = mn_open_session_locked(stream, why, why_cap);
            ReleaseSRWLockExclusive(&g_open_lock);
            free(wanted);
            if (!ok) ReleaseSRWLockShared(&g_lock);
            return ok;
        }
        ReleaseSRWLockShared(&g_lock);
        AcquireSRWLockExclusive(&g_lock);
        if (g_session_url && wanted && strcmp(g_session_url, wanted) != 0) mn_close_session_locked();
        if (!mn_open_session_locked(stream, why, why_cap)) { ReleaseSRWLockExclusive(&g_lock); free(wanted); return 0; }
        ReleaseSRWLockExclusive(&g_lock);
        free(wanted);
    }
}

typedef struct mn_req {
    const wchar_t *verb;
    const char *route;             /* "/mods/..." */
    const char *content_type;      /* NULL: no body */
    const unsigned char *body;     /* the body in memory, or ... */
    HANDLE body_file;              /* ... read from this file (body_len bytes from body_offset) */
    unsigned long long body_offset;
    size_t body_len;
    const wchar_t *headers;        /* extra request headers, each ending in CRLF, or NULL */
    DWORD receive_ms;              /* 0: MN_RECEIVE_MS */
    unsigned *scripts;             /* the answer's X-Mod-Scripts, when it has one */
    unsigned long long max_response;
    unsigned long long expect_total;   /* download progress total when no Content-Length */
    HANDLE sink;                   /* a 2xx body is written here, not returned */
    unsigned long long retained;
    unsigned long long *range_total;
    int head;                      /* HEAD: no body is read */
    int progress_upload;           /* report upload byte progress even for an in-memory body */
    unsigned long long *length;    /* the response's declared Content-Length, when it has one */
    int absolute;                  /* data plane only, URL includes its query */
    modnet_consume_fn consume;      /* exact 206 stream; callback returns a MODNET_* code */
    void *consume_ctx;
    char **etag, **receipt;
} mn_req;

static int mn_cancelled(const modnet_io *io)
{
    return io && io->cancel && InterlockedCompareExchange(io->cancel, 0, 0) != 0;
}

/* The background lane (below): set on its threads, whose every request first yields to the foreground. */
static __declspec(thread) int t_mn_bg;
static int mn_bg_gate(const modnet_io *io);

static int mn_range_number(const wchar_t **at, unsigned long long *value)
{
    const wchar_t *p = *at;
    unsigned long long n = 0;
    if (*p < L'0' || *p > L'9') return 0;
    do {
        unsigned digit = (unsigned)(*p++ - L'0');
        if (n > (~0ull - digit) / 10) return 0;
        n = n * 10 + digit;
    } while (*p >= L'0' && *p <= L'9');
    *at = p;
    *value = n;
    return 1;
}

static int mn_download_range(HINTERNET req, unsigned long long retained, unsigned long long *length,
                             unsigned long long *total)
{
    wchar_t raw[128];
    const wchar_t *p = raw + 6;
    DWORD size = sizeof raw;
    unsigned long long first, last;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                             raw, &size, WINHTTP_NO_HEADER_INDEX) || _wcsnicmp(raw, L"bytes ", 6) ||
        !mn_range_number(&p, &first) || *p++ != L'-' || !mn_range_number(&p, &last) ||
        *p++ != L'/' || !mn_range_number(&p, total) || *p || first != retained || first > last || last >= *total) return 0;
    *length = last - first + 1;
    return 1;
}

static SRWLOCK g_min_lock = SRWLOCK_INIT;
static char g_min_seen[64];
static volatile LONG g_min_told;

/* Each dot-separated number of `a` against `b`'s ("1.2.10" > "1.2.9"); a part that is not a number compares as text.
 * "dev" is never older than anything: a local build is the newest. */
int modnet_version_cmp(const char *a, const char *b)
{
    if (!a || !b) return 0;
    if (!_stricmp(a, "dev")) return _stricmp(b, "dev") ? 1 : 0;
    if (!_stricmp(b, "dev")) return -1;
    while (*a == 'v' || *a == 'V') a++;
    while (*b == 'v' || *b == 'V') b++;
    while (*a || *b) {
        char *ea, *eb;
        unsigned long x = strtoul(a, &ea, 10), y = strtoul(b, &eb, 10);
        if (ea != a && eb != b) { if (x != y) return x < y ? -1 : 1; a = ea; b = eb; }
        else { int c = (unsigned char)*a - (unsigned char)*b; if (c) return c < 0 ? -1 : 1; if (*a) a++; if (*b) b++; continue; }
        if (*a == '.' || *a == '-') a++;
        if (*b == '.' || *b == '-') b++;
    }
    return 0;
}

static void mn_minimum_seen(const wchar_t *value)
{
    char v[64];
    int n = WideCharToMultiByte(CP_UTF8, 0, value, -1, v, (int)sizeof v, NULL, NULL);
    if (n <= 1) return;
    if (modnet_version_cmp(SNAPMAP_PLUS_VERSION, v) >= 0) return;
    AcquireSRWLockExclusive(&g_min_lock);
    strcpy_s(g_min_seen, sizeof g_min_seen, v);
    ReleaseSRWLockExclusive(&g_min_lock);
}

int modnet_newer_needed(void)
{
    int seen;
    AcquireSRWLockShared(&g_min_lock);
    seen = g_min_seen[0] != 0;
    ReleaseSRWLockShared(&g_min_lock);
    if (!seen) return 0;
    return InterlockedCompareExchange(&g_min_told, 1, 0) == 0;
}

const char *modnet_version(void) { return SNAPMAP_PLUS_VERSION; }

static int mn_winhttp_error(modnet_result *r, const char *step)
{
    DWORD e = GetLastError();
    if (e == ERROR_WINHTTP_TIMEOUT) return mn_fail(r, MODNET_E_TIMEOUT, "%s timed out", step);
    if (e == ERROR_WINHTTP_OPERATION_CANCELLED) return mn_fail(r, MODNET_E_CANCELLED, NULL);
    if (e == ERROR_WINHTTP_SECURE_FAILURE) return mn_fail(r, MODNET_E_NET, "%s: TLS failure", step);
    if (e == ERROR_WINHTTP_NAME_NOT_RESOLVED) {
        /* No name resolves: this computer is not connected, as against a store that does not answer. */
        r->offline = 1;
        return mn_fail(r, MODNET_E_NET, "%s: the store host could not be resolved", step);
    }
    if (e == ERROR_WINHTTP_CANNOT_CONNECT) return mn_fail(r, MODNET_E_NET, "%s: cannot connect to the store", step);
    return mn_fail(r, MODNET_E_NET, "%s failed (winhttp %lu)", step, e);
}

typedef struct mn_stream {
    HANDLE ready, closed;
    ULONGLONG last_progress;
    DWORD status, error, bytes;
    int attached;
} mn_stream;

/* The request owner issues one operation at a time and keeps its buffers alive until HANDLE_CLOSING. */
static void CALLBACK mn_stream_callback(HINTERNET req, DWORD_PTR context, DWORD status, void *info, DWORD len)
{
    mn_stream *s = (mn_stream *)context;
    (void)req;
    if (!s) return;
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        SetEvent(s->closed);
        return;
    }
    s->status = status;
    s->error = status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR ? ((WINHTTP_ASYNC_RESULT *)info)->dwError : 0;
    s->bytes = status == WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE || status == WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE
        ? *(DWORD *)info : len;
    SetEvent(s->ready);
}

static int mn_stream_attach(mn_stream *s, HINTERNET req)
{
    DWORD_PTR context = (DWORD_PTR)s;
    DWORD flags = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                  WINHTTP_CALLBACK_FLAG_WRITE_COMPLETE |
                  WINHTTP_CALLBACK_FLAG_DATA_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
                  WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING;
    s->ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->closed = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!s->ready || !s->closed || !WinHttpSetOption(req, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof context)) return 0;
    s->attached = WinHttpSetStatusCallback(req, mn_stream_callback, flags, 0) != WINHTTP_INVALID_STATUS_CALLBACK;
    s->last_progress = GetTickCount64();
    return s->attached;
}

static int mn_completion(mn_stream *s, BOOL started, DWORD expected, const char *step, const modnet_io *io, modnet_result *r)
{
    if (!started && (!s || GetLastError() != ERROR_IO_PENDING)) return mn_winhttp_error(r, step);
    if (!s) return MODNET_OK;
    for (;;) {
        DWORD wait;
        if (mn_cancelled(io)) return mn_fail(r, MODNET_E_CANCELLED, NULL);
        wait = WaitForSingleObject(s->ready, 100);
        if (wait == WAIT_OBJECT_0) {
            if (s->error) { SetLastError(s->error); return mn_winhttp_error(r, step); }
            if (s->status != expected) return mn_fail(r, MODNET_E_PROTOCOL, "unexpected HTTP operation");
            return MODNET_OK;
        }
        if (wait != WAIT_TIMEOUT) return mn_winhttp_error(r, step);
        if (GetTickCount64() - s->last_progress >= MN_RECEIVE_MS)
            return mn_fail(r, MODNET_E_TIMEOUT, "%s timed out waiting for more data", step);
    }
}

/* WinHTTP pools physical connections inside each session by origin. Open one logical request
 * per worker and leave the signed path and query untouched, including percent escapes. */
static int mn_target(const wchar_t *url, wchar_t **host, INTERNET_PORT *port, int *secure, wchar_t **path)
{
    static const wchar_t suffix[] = L".r2.cloudflarestorage.com";
    URL_COMPONENTS u = {0};
    size_t n;
    u.dwStructSize = sizeof u;
    u.dwHostNameLength = u.dwUrlPathLength = u.dwUserNameLength = u.dwPasswordLength = (DWORD)-1;
    if (wcspbrk(url, L"\r\n\t #\\") || !WinHttpCrackUrl(url, 0, 0, &u) || u.dwUserNameLength || u.dwPasswordLength ||
        !(n = u.dwHostNameLength) || !u.dwUrlPathLength || *u.lpszUrlPath != L'/') return 0;
    *host = (wchar_t *)calloc(n + 1, sizeof **host);
    if (!*host) return 0;
    wmemcpy(*host, u.lpszHostName, n);
    *secure = u.nScheme == INTERNET_SCHEME_HTTPS;
    *port = u.nPort;
    if (!*secure && (u.nScheme != INTERNET_SCHEME_HTTP || !mn_is_loopback(g_host) || !mn_is_loopback(*host))) return 0;
    if (*secure && !(*port == g_port && g_secure && !_wcsicmp(g_host, *host)) &&
        !(*port == INTERNET_DEFAULT_HTTPS_PORT && n > wcslen(suffix) && !_wcsicmp(*host + n - wcslen(suffix), suffix)))
        return 0;
    *path = _wcsdup(u.lpszUrlPath);
    return *path != NULL;
}

static char *mn_header(HINTERNET req, const wchar_t *name, int unquote)
{
    DWORD bytes = 0;
    wchar_t *v;
    char *out = NULL;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, name, NULL, &bytes, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes || !(v = (wchar_t *)malloc(bytes))) return NULL;
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, name, v, &bytes, WINHTTP_NO_HEADER_INDEX)) {
        size_t len = wcslen(v), start = 0;
        if (unquote && len >= 2 && v[0] == L'"' && v[len - 1] == L'"') { start++; v[len - 1] = 0; }
        out = sh_textf("%ls", v + start);
    }
    free(v);
    return out;
}

/* One HTTP exchange. MODNET_OK means a complete response arrived (any
 * status, in r->status); the body is returned malloc'd and NUL-terminated. */
static int mn_exchange(const mn_req *q, unsigned char **resp, size_t *resp_len, const modnet_io *io, modnet_result *r)
{
    HINTERNET conn = NULL, req = NULL;
    wchar_t *path = NULL, *wroute = NULL, *headers = NULL, *ct = NULL, *host = NULL;
    INTERNET_PORT port;
    int secure;
    unsigned char *chunkbuf = NULL;
    int units;
    char why[160];
    DWORD status = 0, size, policy, features;
    unsigned char *buf = NULL;
    size_t got = 0, cap = 0;
    unsigned long long declared = 0, cap_bytes, retained = 0, full = 0;
    int code = MODNET_OK, have_declared = 0, decomp_on = 0;
    mn_stream download = {0}, *stream = q->sink || q->absolute ? &download : NULL;

    *resp = NULL;
    *resp_len = 0;
    r->status = 0;
    if (mn_cancelled(io)) return mn_fail(r, MODNET_E_CANCELLED, NULL);
    if (t_mn_bg && mn_bg_gate(io) != MODNET_OK) return mn_fail(r, MODNET_E_CANCELLED, NULL);
    units = MultiByteToWideChar(CP_UTF8, 0, q->route, -1, NULL, 0);
    if (units <= 0 || !(wroute = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)units)) ||
        !MultiByteToWideChar(CP_UTF8, 0, q->route, -1, wroute, units)) {
        free(wroute);
        return mn_fail(r, MODNET_E_ARG, "bad route");
    }
    why[0] = 0;
    if (!mn_acquire(stream != NULL, why, sizeof why)) {
        free(wroute);
        return mn_fail(r, MODNET_E_CONFIG, "%s", why[0] ? why : "no mod store address");
    }
    port = g_port;
    secure = g_secure;
    if (q->absolute) {
        if (!mn_target(wroute, &host, &port, &secure, &path)) {
            code = mn_fail(r, MODNET_E_PROTOCOL, "the transfer URL is not a store or R2 address");
            goto done;
        }
    } else path = sh_wtextf(L"%s%s", g_prefix, wroute);
    if (!path) { code = mn_fail(r, MODNET_E_ARG, "out of memory"); goto done; }
    conn = WinHttpConnect(g_sessions[stream != NULL], host ? host : g_host, port, 0);
    if (!conn) { code = mn_winhttp_error(r, "connect"); goto done; }
    req = WinHttpOpenRequest(conn, q->verb, path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             (secure ? WINHTTP_FLAG_SECURE : 0) | (q->absolute ? WINHTTP_FLAG_ESCAPE_DISABLE : 0));
    if (!req) { code = mn_winhttp_error(r, "open request"); goto done; }
    if (stream && !mn_stream_attach(stream, req)) { code = mn_winhttp_error(r, "prepare download"); goto done; }
    /* The store never redirects; following one could send content elsewhere. */
    policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy);
    features = WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof features);
    if (!q->sink && (!q->headers || !wcsstr(q->headers, L"Range:"))) {
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        decomp_on = WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof decomp) != 0;
    }
    if (q->receive_ms) WinHttpSetTimeouts(req, MN_RESOLVE_MS, MN_CONNECT_MS, MN_SEND_MS, (int)q->receive_ms);
    if (q->content_type) {
        units = MultiByteToWideChar(CP_UTF8, 0, q->content_type, -1, NULL, 0);
        if (units > 0 && (ct = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)units)))
            MultiByteToWideChar(CP_UTF8, 0, q->content_type, -1, ct, units);
        /* Content-Length is written by WinHTTP from the total length below,
         * zero included, for every request that has a body. */
        if (ct)
            headers = sh_wtextf(L"Content-Type: %s\r\nAccept: application/json, application/octet-stream\r\n%s", ct,
                                q->headers ? q->headers : L"");
    } else {
        headers = sh_wtextf(L"Accept: application/json, application/octet-stream\r\n%s", q->headers ? q->headers : L"");
    }
    if (!headers) { code = mn_fail(r, MODNET_E_ARG, "out of memory"); goto done; }
    r->requests++;
    code = mn_completion(stream, WinHttpSendRequest(req, headers, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0,
                         q->content_type ? (DWORD)q->body_len : 0, (DWORD_PTR)stream),
                         WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, "send", io, r);
    if (code != MODNET_OK) goto done;
    if (stream) stream->last_progress = GetTickCount64();
    if (q->content_type && q->body_len) {
        size_t off = 0;
        if (q->body_file) {
            LARGE_INTEGER from;
            from.QuadPart = (LONGLONG)q->body_offset;
            chunkbuf = (unsigned char *)malloc(MN_UPLOAD_CHUNK);
            if (!chunkbuf) { code = mn_fail(r, MODNET_E_NOMEM, NULL); goto done; }
            if (!SetFilePointerEx(q->body_file, from, NULL, FILE_BEGIN)) {
                code = mn_fail(r, MODNET_E_ARG, "the archive file cannot be read (error %lu)", GetLastError());
                goto done;
            }
        }
        while (off < q->body_len) {
            DWORD step = q->absolute ? MN_UPLOAD_CHUNK : MN_CHUNK / 2;
            DWORD chunk = (DWORD)((q->body_len - off) > step ? step : (q->body_len - off)), wrote = 0;
            const unsigned char *from = q->body ? q->body + off : NULL;
            if (mn_cancelled(io)) { code = mn_fail(r, MODNET_E_CANCELLED, NULL); goto done; }
            if (chunkbuf) {
                DWORD rd = 0;
                if (!ReadFile(q->body_file, chunkbuf, chunk, &rd, NULL) || rd != chunk) {
                    code = mn_fail(r, MODNET_E_ARG, "the archive file changed while it was sent");
                    goto done;
                }
                from = chunkbuf;
            }
            code = mn_completion(stream, WinHttpWriteData(req, from, chunk, stream ? NULL : &wrote),
                                 WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE, "upload", io, r);
            if (code != MODNET_OK) goto done;
            if (stream) { wrote = stream->bytes; stream->last_progress = GetTickCount64(); }
            if (wrote != chunk) { code = mn_fail(r, MODNET_E_NET, "short upload"); goto done; }
            off += wrote;
            r->sent += wrote;
            /* Progress follows an archive's or media upload's bytes, never a small JSON body. */
            if (io && io->progress && (q->body_file || q->progress_upload)) io->progress(io->context, off, q->body_len);
        }
    }
    code = mn_completion(stream, WinHttpReceiveResponse(req, NULL), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, "response", io, r);
    if (code != MODNET_OK) goto done;
    if (stream) stream->last_progress = GetTickCount64();
    size = sizeof status;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &size, WINHTTP_NO_HEADER_INDEX)) {
        code = mn_fail(r, MODNET_E_PROTOCOL, "no status line");
        goto done;
    }
    r->status = (int)status;
    {
        /* A busy store says when to ask again (seconds); the client waits it out. */
        wchar_t ra[32];
        DWORD n = sizeof ra;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX, ra, &n,
                                WINHTTP_NO_HEADER_INDEX)) {
            unsigned long secs = wcstoul(ra, NULL, 10);
            r->retry_after_ms = secs > 86400ul ? 86400000ull : (unsigned long long)secs * 1000ull;
        }
    }
    {
        /* The oldest product the store still serves; remembered for the once-per-start notice. */
        wchar_t mv[64];
        DWORD n = sizeof mv;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, L"X-Snapmap-Plus-Minimum", mv, &n, WINHTTP_NO_HEADER_INDEX))
            mn_minimum_seen(mv);
    }
    {
        wchar_t cl[32];
        DWORD n = sizeof cl;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, cl, &n,
                                WINHTTP_NO_HEADER_INDEX)) {
            wchar_t *end = NULL;
            declared = _wcstoui64(cl, &end, 10);
            have_declared = end && end != cl && *end == 0;
        }
        if (decomp_on && have_declared) {
            wchar_t ce[32];
            DWORD cen = sizeof ce;
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_ENCODING, WINHTTP_HEADER_NAME_BY_INDEX, ce, &cen,
                                    WINHTTP_NO_HEADER_INDEX) && ce[0])
                have_declared = 0;
        }
    }
    if (q->length && have_declared) *q->length = declared;
    if (q->scripts) {
        wchar_t sv[32];
        DWORD n = sizeof sv;
        *q->scripts = 0;
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, L"X-Mod-Scripts", sv, &n, WINHTTP_NO_HEADER_INDEX))
            *q->scripts = (unsigned)wcstoul(sv, NULL, 10);
    }
    if (q->etag && status < 300) {
        *q->etag = mn_header(req, L"ETag", 1);
        *q->receipt = mn_header(req, L"X-Transfer-Receipt", 0);
        if (!*q->etag || !**q->etag) { code = mn_fail(r, MODNET_E_PROTOCOL, "missing upload receipt"); goto done; }
    }
    if (q->consume && status < 300) {
        unsigned long long length;
        if (status != 206 || !mn_download_range(req, q->retained, &length, &full) ||
            length != q->max_response || (have_declared && declared != length)) {
            code = mn_fail(r, MODNET_E_PROTOCOL, "the store sent a different transfer range");
            goto done;
        }
        have_declared = 1;
        declared = length;
        full = length;
    } else if (q->sink && status == 206) {
        unsigned long long length;
        if (!mn_download_range(req, q->retained, &length, &full) || (have_declared && length != declared)) {
            code = mn_fail(r, MODNET_E_PROTOCOL, "the store sent a different byte range");
            goto done;
        }
        have_declared = 1;
        declared = length;
        retained = q->retained;
        *q->range_total = full;
        if (io && io->progress) io->progress(io->context, retained, full);
    } else if (q->sink && status == 200 && q->retained) {
        LARGE_INTEGER start = {0};
        if (!SetFilePointerEx(q->sink, start, NULL, FILE_BEGIN) || !SetEndOfFile(q->sink)) {
            code = mn_fail(r, MODNET_E_ARG, "the download cannot be restarted (error %lu)", GetLastError());
            goto done;
        }
    }
    if (q->head) {
        /* A HEAD answer has no body, whatever its Content-Length says. */
        buf = (unsigned char *)malloc(1);
        if (!buf) { code = mn_fail(r, MODNET_E_NOMEM, NULL); goto done; }
        buf[0] = 0;
        *resp = buf;
        buf = NULL;
        goto done;
    }
    /* A refusal's JSON error is read up to a finite cap so large error bodies cannot wrap or exhaust memory. */
    cap_bytes = status >= 300 ? (4ull << 20) : q->max_response;
    if (status < 300 && have_declared && declared > cap_bytes) {
        code = mn_fail(r, MODNET_E_TOO_LARGE, "the response is larger than %llu bytes", cap_bytes);
        goto done;
    }
    if (q->sink && have_declared && status < 300) cap_bytes = declared;
    if ((q->sink || q->consume) && status < 300) cap = MN_CHUNK + 1;   /* one chunk at a time, written out */
    else cap = (size_t)(have_declared && declared < cap_bytes ? declared : (cap_bytes < 65536 ? cap_bytes : 65536)) + 1;
    buf = (unsigned char *)malloc(cap);
    if (!buf) { code = mn_fail(r, MODNET_E_NOMEM, NULL); goto done; }
    for (;;) {
        DWORD avail = 0, rd = 0;
        if (mn_cancelled(io)) { code = mn_fail(r, MODNET_E_CANCELLED, NULL); goto done; }
        if (q->consume && status < 300) {
            /* QueryDataAvailable can report only one small receive buffer. Read directly instead. */
            code = mn_completion(stream, WinHttpReadData(req, buf, MN_CHUNK, NULL),
                                 WINHTTP_CALLBACK_STATUS_READ_COMPLETE, "download", io, r);
            if (code != MODNET_OK) goto done;
            rd = stream->bytes;
            if (!rd) break;
            if (rd > declared - got) { code = mn_fail(r, MODNET_E_PROTOCOL, "range too long"); goto done; }
            code = q->consume(q->consume_ctx, buf, rd);
            if (code != MODNET_OK) goto done;
            got += rd;
            r->received += rd;
            stream->last_progress = GetTickCount64();
            if (io && io->progress) io->progress(io->context, got, declared);
            continue;
        }
        code = mn_completion(stream, WinHttpQueryDataAvailable(req, stream ? NULL : &avail),
                             WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE, "download", io, r);
        if (code != MODNET_OK) goto done;
        if (stream) avail = stream->bytes;
        if (avail == 0) break;
        if ((unsigned long long)got + avail > cap_bytes) {
            if (status >= 300) break;   /* enough of a refusal to read its cause */
            code = mn_fail(r, MODNET_E_TOO_LARGE, "the response is larger than %llu bytes", cap_bytes);
            goto done;
        }
        if (q->sink && status < 300) {
            DWORD put, want = avail > MN_CHUNK ? MN_CHUNK : avail;
            code = mn_completion(stream, WinHttpReadData(req, buf, want, NULL),
                                 WINHTTP_CALLBACK_STATUS_READ_COMPLETE, "download", io, r);
            if (code != MODNET_OK) goto done;
            rd = stream->bytes;
            if (!rd) break;
            if (!WriteFile(q->sink, buf, rd, &put, NULL) || put != rd) {
                code = mn_fail(r, MODNET_E_ARG, "the download cannot be written (error %lu)", GetLastError());
                goto done;
            }
            got += rd;
            stream->last_progress = GetTickCount64();
            r->received += rd;
            if (io && io->progress) io->progress(io->context, retained + got, full ? full : declared);
            continue;
        }
        if (got + avail + 1 > cap) {
            size_t need = got + avail + 1;
            size_t want = cap <= ((size_t)-1) / 2 ? cap * 2 : need;
            unsigned char *grown;
            if (want < need) want = need;
            if (cap_bytes < (unsigned long long)-1 && (unsigned long long)want > cap_bytes + 1)
                want = (size_t)(cap_bytes + 1);
            if (!want) { code = mn_fail(r, MODNET_E_NOMEM, NULL); goto done; }
            grown = (unsigned char *)realloc(buf, want);
            if (!grown) { code = mn_fail(r, MODNET_E_NOMEM, NULL); goto done; }
            buf = grown;
            cap = want;
        }
        code = mn_completion(stream, WinHttpReadData(req, buf + got, avail, stream ? NULL : &rd),
                             WINHTTP_CALLBACK_STATUS_READ_COMPLETE, "download", io, r);
        if (code != MODNET_OK) goto done;
        if (stream) { rd = stream->bytes; stream->last_progress = GetTickCount64(); }
        if (rd == 0) break;
        got += rd;
        r->received += rd;
        /* Progress follows the body that is the transfer: the upload for a
         * request with a body, else the download. */
        if (io && io->progress && status < 300 && !q->content_type)
            io->progress(io->context, got, have_declared ? declared : q->expect_total);
    }
    if (status < 300 && have_declared && declared != got) {
        code = mn_fail(r, MODNET_E_PROTOCOL, "the response ended early (%zu of %llu bytes)", got, declared);
        goto done;
    }
    if ((q->sink || q->consume) && status < 300) got = 0;   /* the body went to the file */
    buf[got] = 0;
    *resp = buf;
    *resp_len = got;
    buf = NULL;
done:
    if (req) WinHttpCloseHandle(req);
    if (download.attached) WaitForSingleObject(download.closed, INFINITE);
    free(host);
    free(chunkbuf);
    if (download.closed) CloseHandle(download.closed);
    if (download.ready) CloseHandle(download.ready);
    free(buf);
    if (conn) WinHttpCloseHandle(conn);
    ReleaseSRWLockShared(&g_lock);
    free(path);
    free(wroute);
    free(headers);
    free(ct);
    if (code == MODNET_OK) r->code = MODNET_OK;
    return code;
}

/* The store's {"error": "..."} text, whole, printable ASCII only (malloc'd),
 * or NULL. */
static char *mn_error_text(const unsigned char *body, size_t len)
{
    mpj *root;
    const mpj *e;
    size_t i, w = 0;
    char *out = NULL;
    if (!body || !len) return NULL;
    root = mpj_parse((const char *)body, len);
    if (!root) return NULL;
    e = root->type == MPJ_OBJ ? mpj_get(root, "error") : NULL;
    if (e && e->type == MPJ_STR && e->text && (out = (char *)malloc(strlen(e->text) + 1)) != NULL) {
        for (i = 0; e->text[i]; i++) {
            unsigned char c = (unsigned char)e->text[i];
            if (c >= 0x20 && c < 0x7f) out[w++] = (char)c;
        }
        out[w] = 0;
        if (!w) { free(out); out = NULL; }
    }
    mpj_free(root);
    return out;
}

/* A 403 the store gave for its quota: {"error":"quota", "message"?, and the bytes as "claimedBytes"/"limitBytes"
 * (or "used"/"limit")}. 1 with r->quota_used and r->quota_limit (0 when not given) and *cause the sentence to show
 * (the store's "message", else one made of the numbers; malloc'd). */
static int mn_quota(modnet_result *r, const unsigned char *body, size_t len, char **cause)
{
    mpj *root = body && len ? mpj_parse((const char *)body, len) : NULL;
    const mpj *e = root && root->type == MPJ_OBJ ? mpj_get(root, "error") : NULL, *m, *u, *l;
    int quota = e && e->type == MPJ_STR && e->text && !strcmp(e->text, "quota");
    if (quota) {
        const mpj *sc = mpj_get(root, "scope");
        u = mpj_get(root, "claimedBytes");
        if (!u) u = mpj_get(root, "used");
        l = mpj_get(root, "limitBytes");
        if (!l) l = mpj_get(root, "limit");
        r->quota_used = u && mpj_is_num(u) && mpj_int(u) > 0 ? (unsigned long long)mpj_int(u) : 0;
        r->quota_limit = l && mpj_is_num(l) && mpj_int(l) > 0 ? (unsigned long long)mpj_int(l) : 0;
        m = mpj_get(root, "message");
        free(*cause);
        *cause = NULL;
        if (m && m->type == MPJ_STR && m->text && m->text[0]) {
            /* printable ASCII only, as every store sentence */
            size_t i, w = 0;
            if ((*cause = (char *)malloc(strlen(m->text) + 1)) != NULL) {
                for (i = 0; m->text[i]; i++)
                    if ((unsigned char)m->text[i] >= 0x20 && (unsigned char)m->text[i] < 0x7f) (*cause)[w++] = m->text[i];
                (*cause)[w] = 0;
                if (!w) { free(*cause); *cause = NULL; }
            }
        }
        if (!*cause && sc && sc->type == MPJ_STR && sc->text && sc->text[0]) {
            /* Workshop caps (api/workshop.js): scope is "release", "mod" or "account", limit in bytes. */
            if (!strcmp(sc->text, "release") && r->quota_limit)
                *cause = sh_textf("This release is larger than the Workshop's %.0f MB limit for one release",
                                  (double)r->quota_limit / 1048576.0);
            else if (!strcmp(sc->text, "mod") && r->quota_limit)
                *cause = sh_textf("This mod reached the Workshop's %.0f MB storage limit for one mod",
                                  (double)r->quota_limit / 1048576.0);
            else if (!strcmp(sc->text, "account") && r->quota_limit)
                *cause = sh_textf("Your Workshop account reached its %.0f MB storage limit",
                                  (double)r->quota_limit / 1048576.0);
            else if (r->quota_limit)
                *cause = sh_textf("This reached the Workshop's %.0f MB storage limit",
                                  (double)r->quota_limit / 1048576.0);
            else
                *cause = sh_text("This reached the Workshop's storage limit");
        }
        if (!*cause && r->quota_limit)
            *cause = sh_textf("This publishing key holds %.0f MB of the %.0f MB the mod store keeps for one key; unpublish "
                              "maps you no longer need", (double)r->quota_used / 1048576.0,
                              (double)r->quota_limit / 1048576.0);
        if (!*cause) *cause = sh_text("This publishing key has used all of its storage on the mod store; unpublish maps you "
                                      "no longer need");
    }
    mpj_free(root);
    return quota;
}

/* Map a refusal status onto a code with the store's cause. */
static int mn_status_fail(modnet_result *r, const unsigned char *body, size_t len, const char *what)
{
    char *cause;
    int code;
    int s = r->status;
    cause = mn_error_text(body, len);
    if (s == 400 || s == 411 || s == 415 || s == 422) code = MODNET_E_REFUSED;
    else if (s == 403 && mn_quota(r, body, len, &cause)) code = MODNET_E_QUOTA;   /* never 429: that is the rate */
    else if (s == 403) code = MODNET_E_FORBIDDEN;
    else if (s == 404) code = MODNET_E_NOT_FOUND;
    else if (s == 409) code = MODNET_E_CONFLICT;
    else if (s == 413) code = MODNET_E_TOO_LARGE;
    else if (s == 429) code = MODNET_E_RATE;
    else if (s == 451) code = MODNET_E_BLOCKED;
    else if (s == 410) code = MODNET_E_RETIRED;
    else if (s >= 500 && s < 600) code = MODNET_E_UNAVAILABLE;
    else code = MODNET_E_HTTP;
    /* The store's own sentence is the message, alone; the status stays in
     * r->status for the caller's log. */
    (void)what;
    r->code = code;
    if (cause) mn_message(r, cause);
    else r->message = modnet_code_text(code);
    return code;
}

static void mn_begin(modnet_result *r, double *t0)
{
    memset(r, 0, sizeof *r);
    *t0 = mn_now_ms();
}

static int mn_end(modnet_result *r, double t0, int code)
{
    r->ms = mn_now_ms() - t0;
    r->code = code;
    if (code == MODNET_OK) r->message = "";
    else if (!r->message || !r->message[0]) r->message = modnet_code_text(code);
    return code;
}

typedef struct mn_buf { char *p; size_t n, cap; int bad; } mn_buf;

static void mn_put(mn_buf *b, const char *s, size_t n)
{
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t want = b->cap ? b->cap * 2 : 256;
        char *g;
        while (want < b->n + n + 1) want *= 2;
        g = (char *)realloc(b->p, want);
        if (!g) { b->bad = 1; return; }
        b->p = g;
        b->cap = want;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void mn_puts(mn_buf *b, const char *s) { mn_put(b, s, strlen(s)); }

/* A JSON string with '"', '\\' and control characters escaped. */
static void mn_put_json_string_n(mn_buf *b, const char *s, size_t len)
{
    size_t i;
    mn_put(b, "\"", 1);
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') mn_put(b, "\\\"", 2);
        else if (c == '\\') mn_put(b, "\\\\", 2);
        else if (c == '\n') mn_put(b, "\\n", 2);
        else if (c == '\r') mn_put(b, "\\r", 2);
        else if (c == '\t') mn_put(b, "\\t", 2);
        else if (c < 0x20) {
            char esc[8];
            _snprintf_s(esc, sizeof esc, _TRUNCATE, "\\u%04x", c);
            mn_puts(b, esc);
        } else mn_put(b, (const char *)&c, 1);
    }
    mn_put(b, "\"", 1);
}

static void mn_put_json_string(mn_buf *b, const char *s)
{
    mn_put_json_string_n(b, s, strlen(s));
}

static char *mn_clean_ascii_str(const char *s)
{
    char *out;
    size_t i, w = 0;
    if (!s || !s[0]) return NULL;
    out = (char *)malloc(strlen(s) + 1);
    if (!out) return NULL;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c < 0x7f) out[w++] = (char)c;
    }
    out[w] = 0;
    if (!w) { free(out); return NULL; }
    return out;
}

typedef struct mn_hashset { char (*v)[MODNET_HASH_HEX + 1]; int n, cap; } mn_hashset;

static int mn_set_has(const mn_hashset *s, const char *h)
{
    int i;
    for (i = 0; i < s->n; i++) if (memcmp(s->v[i], h, MODNET_HASH_HEX) == 0) return 1;
    return 0;
}

static int mn_set_add(mn_hashset *s, const char *h)
{
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 64;
        char (*g)[MODNET_HASH_HEX + 1] = (char (*)[MODNET_HASH_HEX + 1])realloc(s->v, sizeof *s->v * (size_t)cap);
        if (!g) return 0;
        s->v = g;
        s->cap = cap;
    }
    memcpy(s->v[s->n], h, MODNET_HASH_HEX);
    s->v[s->n][MODNET_HASH_HEX] = 0;
    s->n++;
    return 1;
}

/* The signed headers of a write, from the signer, for a body of SHA-256 `body_sha`.
 * NULL with the failure set in r when there is no signer or it fails. */
static wchar_t *mn_sign(const modnet_signer *signer, const char *method, const char *route, const char *body_sha,
                        modnet_result *r)
{
    wchar_t *headers = NULL;
    if (!signer || !signer->sign) { mn_fail(r, MODNET_E_ARG, "no publishing key signs this request"); return NULL; }
    if (!signer->sign(signer->context, method, route, NULL, body_sha, &headers) || !headers) {
        free(headers);
        mn_fail(r, MODNET_E_ARG, "the publishing key could not sign the request");
        return NULL;
    }
    return headers;
}

int modnet_transfer_post(const char *route, const char *body, size_t len, const modnet_signer *signer,
                         char **response, size_t *response_len, const modnet_io *io, modnet_result *r)
{
    mn_req q = {0};
    char sha[65];
    wchar_t *headers = NULL;
    double t0;
    int code;
    mn_begin(r, &t0);
    if (len > MAXDWORD) return mn_end(r, t0, MODNET_E_TOO_LARGE);
    if (signer) {
        sh_mb_sha256_hex(body, len, sha);
        if (!(headers = mn_sign(signer, "POST", route, sha, r))) return mn_end(r, t0, MODNET_E_KEY);
    }
    q.verb = L"POST";
    q.route = route;
    q.body = (const unsigned char *)body;
    q.body_len = len;
    q.content_type = "application/json";
    q.headers = headers;
    q.receive_ms = MN_COMPLETE_MS;
    q.max_response = (size_t)-1;
    code = mn_exchange(&q, (unsigned char **)response, response_len, io, r);
    free(headers);
    if (!code && (r->status < 200 || r->status >= 300))
        code = mn_status_fail(r, (unsigned char *)*response, *response_len, route);
    return mn_end(r, t0, code);
}

int modnet_transfer_get(const char *url, unsigned long long offset, size_t len, modnet_consume_fn consume,
                        void *context, const modnet_io *io, modnet_result *r)
{
    mn_req q = {0};
    unsigned char *response = NULL;
    size_t n = 0;
    wchar_t range[96];
    double t0;
    int code;
    mn_begin(r, &t0);
    if (!url || !consume || !len || offset > (size_t)-1 - len) return mn_end(r, t0, MODNET_E_ARG);
    swprintf_s(range, _countof(range), L"Range: bytes=%llu-%llu\r\n", offset, offset + len - 1);
    q.verb = L"GET";
    q.route = url;
    q.absolute = 1;
    q.headers = range;
    q.retained = offset;
    q.max_response = len;
    q.consume = consume;
    q.consume_ctx = context;
    code = mn_exchange(&q, &response, &n, io, r);
    if (!code && r->status != 206) code = mn_status_fail(r, response, n, "download");
    free(response);
    return mn_end(r, t0, code);
}

int modnet_transfer_put(const char *url, const char *sha, const void *bytes, const char *file,
                        unsigned long long offset, size_t len, char **etag, char **receipt,
                        const modnet_io *io, modnet_result *r)
{
    mn_req q = {0};
    unsigned char digest[32], *response = NULL;
    wchar_t b64[45], headers[96];
    DWORD size = sizeof digest;
    size_t n = 0;
    double t0;
    int code;
    mn_begin(r, &t0);
    *etag = *receipt = NULL;
    if (!url || !modnet_valid_hash(sha) || (!file && !bytes && len) || len > MAXDWORD ||
        !CryptStringToBinaryA(sha, 64, CRYPT_STRING_HEXRAW, digest, &size, NULL, NULL))
        return mn_end(r, t0, MODNET_E_ARG);
    size = _countof(b64);
    if (!CryptBinaryToStringW(digest, sizeof digest, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64, &size))
        return mn_end(r, t0, MODNET_E_ARG);
    swprintf_s(headers, _countof(headers), L"x-amz-checksum-sha256: %s\r\n", b64);
    q.verb = L"PUT";
    q.route = url;
    q.absolute = 1;
    q.headers = headers;
    q.content_type = "application/octet-stream";
    q.progress_upload = 1;
    q.body = (const unsigned char *)bytes;
    q.body_len = len;
    q.body_offset = offset;
    q.max_response = MN_SMALL_BODY;
    q.etag = etag;
    q.receipt = receipt;
    if (file) {
        wchar_t *w = sh_mb_wpath(file);
        if (!w) return mn_end(r, t0, MODNET_E_NOMEM);
        q.body_file = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
        free(w);
        if (q.body_file == INVALID_HANDLE_VALUE) return mn_end(r, t0, MODNET_E_LOCAL);
    }
    code = mn_exchange(&q, &response, &n, io, r);
    if (q.body_file) CloseHandle(q.body_file);
    if (!code && (r->status < 200 || r->status >= 300)) code = mn_status_fail(r, response, n, "upload");
    free(response);
    return mn_end(r, t0, code);
}

/* A small signed JSON POST: the answer in *resp (malloc'd). */
static int mn_signed_post(const char *route, const char *body, size_t len, const modnet_signer *signer, DWORD receive_ms,
                          unsigned char **resp, size_t *rlen, const modnet_io *io, modnet_result *r)
{
    char sha[MODNET_HASH_HEX + 1];
    wchar_t *headers;
    mn_req q;
    int code;
    sh_mb_sha256_hex(body, len, sha);
    if (!(headers = mn_sign(signer, "POST", route, sha, r))) return r->code ? r->code : MODNET_E_ARG;
    memset(&q, 0, sizeof q);
    q.verb = L"POST";
    q.route = route;
    q.content_type = "application/json";
    q.body = (const unsigned char *)body;
    q.body_len = len;
    q.headers = headers;
    q.receive_ms = receive_ms;
    q.max_response = MN_SMALL_BODY * 16;
    code = mn_exchange(&q, resp, rlen, io, r);
    free(headers);
    return code;
}

/* A JSON array of 64-hex strings from member `key` of the answer: *out (malloc'd, *n of them). */
static int mn_hash_list(const mpj *root, const char *key, char (**out)[MODNET_HASH_HEX + 1], size_t *n)
{
    const mpj *a = root && root->type == MPJ_OBJ ? mpj_get(root, key) : NULL;
    int i;
    *out = NULL;
    *n = 0;
    if (!a) return 1;
    if (a->type != MPJ_ARR) return 0;
    if (a->n && !(*out = calloc((size_t)a->n, sizeof **out))) return 0;
    for (i = 0; i < a->n; i++) {
        if (!a->items[i] || a->items[i]->type != MPJ_STR || !modnet_valid_hash(a->items[i]->text)) { free(*out); *out = NULL; *n = 0; return 0; }
        strcpy_s((*out)[*n], MODNET_HASH_HEX + 1, a->items[i]->text);
        (*n)++;
    }
    return 1;
}

int modnet_unit_status(const char *const *hashes, size_t n, int *states, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    double t0;
    size_t at = 0;
    int code = MODNET_OK;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if ((n && (!hashes || !states))) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    for (size_t i = 0; i < n; i++) {
        if (!modnet_valid_hash(hashes[i])) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "bad unit hash"));
        states[i] = MODNET_UNIT_MISSING;
    }
    while (at < n && code == MODNET_OK) {
        size_t batch = n - at > MODNET_UNITS_MAX ? MODNET_UNITS_MAX : n - at, i;
        mn_buf body = {0};
        unsigned char *resp = NULL;
        size_t rlen = 0;
        mn_req q;
        mn_puts(&body, "{\"units\":[");
        for (i = 0; i < batch; i++) {
            if (i) mn_puts(&body, ",");
            mn_puts(&body, "\"");
            mn_put(&body, hashes[at + i], MODNET_HASH_HEX);
            mn_puts(&body, "\"");
        }
        mn_puts(&body, "]}");
        if (body.bad) { free(body.p); code = mn_fail(r, MODNET_E_NOMEM, NULL); break; }
        memset(&q, 0, sizeof q);
        q.verb = L"POST";
        q.route = "/mods/units";
        q.content_type = "application/json";
        q.body = (const unsigned char *)body.p;
        q.body_len = body.n;
        q.max_response = MN_SMALL_BODY * 64;
        code = mn_exchange(&q, &resp, &rlen, io, r);
        free(body.p);
        if (code == MODNET_OK && r->status != 200) code = mn_status_fail(r, resp, rlen, "units");
        else if (code == MODNET_OK) {
            mpj *root = mpj_parse((const char *)resp, rlen);
            if (!root || root->type != MPJ_OBJ) code = mn_fail(r, MODNET_E_PROTOCOL, "units: the answer is not an object");
            for (i = 0; code == MODNET_OK && i < batch; i++) {
                const mpj *s = mpj_get(root, hashes[at + i]);
                if (!s || s->type != MPJ_STR) { code = mn_fail(r, MODNET_E_PROTOCOL, "units: the answer leaves out a unit"); break; }
                states[at + i] = mpj_str_is(s, "held") ? MODNET_UNIT_HELD : mpj_str_is(s, "removed") ? MODNET_UNIT_REMOVED
                                                                                                    : MODNET_UNIT_MISSING;
            }
            mpj_free(root);
        }
        free(resp);
        at += batch;
    }
    return mn_end(r, t0, code);
}

/* GET `route` into `out_path`, resuming from `have` bytes the file already holds (Range); a 200 answer to a range
 * means the store sent the whole object, which is written from the start. */
static int mn_get_resumed(const char *route, const char *out_path, unsigned long long have, const modnet_io *io,
                          modnet_result *r)
{
    unsigned char *resp = NULL;
    size_t rlen = 0;
    wchar_t *wpath, *range = NULL;
    HANDLE h;
    mn_req q;
    LARGE_INTEGER at;
    int code;
    if (!(wpath = sh_mb_wpath(out_path))) return mn_fail(r, MODNET_E_NOMEM, NULL);
    for (;;) {
        unsigned long long full = 0, before = r->received;
        h = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, have ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) { free(wpath); return mn_fail(r, MODNET_E_ARG, "the download cannot be written (error %lu)", GetLastError()); }
        at.QuadPart = (LONGLONG)have;
        if (!SetFilePointerEx(h, at, NULL, FILE_BEGIN) || !SetEndOfFile(h)) {
            CloseHandle(h);
            free(wpath);
            return mn_fail(r, MODNET_E_ARG, "the download cannot be written (error %lu)", GetLastError());
        }
        free(range);
        range = have ? sh_wtextf(L"Range: bytes=%llu-\r\n", have) : NULL;
        memset(&q, 0, sizeof q);
        q.verb = L"GET";
        q.route = route;
        q.max_response = ~0ull;
        q.sink = h;
        q.retained = have;
        q.range_total = &full;
        q.headers = range;
        code = mn_exchange(&q, &resp, &rlen, io, r);
        CloseHandle(h);
        if (code == MODNET_OK && r->status == 206 && have + (r->received - before) < full) {
            /* The store returned only part of the requested suffix. */
            free(resp);
            resp = NULL;
            have += r->received - before;
            continue;
        }
        /* A complete partial may receive 416. Its caller still verifies the file. */
        if (code == MODNET_OK && r->status != 200 && r->status != 206 && !(r->status == 416 && have))
            code = mn_status_fail(r, resp, rlen, "download");
        break;
    }
    free(range);
    free(resp);
    free(wpath);
    return code;
}

int modnet_get_blob(const char *sha, const char *out_path, unsigned long long have, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[96];
    double t0;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (!modnet_valid_hash(sha) || !out_path || !out_path[0]) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/blob/%s", sha);
    return mn_end(r, t0, mn_get_resumed(route, out_path, have, io, r));
}

int modnet_get_unit_archive(const char *hash, const unsigned char *mask, size_t mask_len, const char *out_path,
                            unsigned long long have, const modnet_io *io, modnet_result *r)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    modnet_result local;
    char *route;
    size_t i, at;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (!modnet_valid_hash(hash) || !out_path || !out_path[0] || (mask_len && !mask)) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    /* The route, and the mask as base64url without padding: 4 characters for each 3 bytes. */
    if (!(route = (char *)malloc(64 + 32 + (mask_len + 2) / 3 * 4 + 1))) return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL));
    at = (size_t)sprintf_s(route, 64 + 32, "/mods/unit/%s/archive%s", hash, mask_len ? "?want=" : "");
    for (i = 0; i < mask_len; i += 3) {
        unsigned v = (unsigned)mask[i] << 16 | (i + 1 < mask_len ? (unsigned)mask[i + 1] << 8 : 0) | (i + 2 < mask_len ? mask[i + 2] : 0);
        route[at++] = b64[(v >> 18) & 63];
        route[at++] = b64[(v >> 12) & 63];
        if (i + 1 < mask_len) route[at++] = b64[(v >> 6) & 63];
        if (i + 2 < mask_len) route[at++] = b64[v & 63];
    }
    route[at] = 0;
    code = mn_get_resumed(route, out_path, have, io, r);
    free(route);
    return mn_end(r, t0, code);
}

int modnet_begin_unit(const char *hash, const char *manifest, size_t len, const modnet_signer *signer, int *held,
                      char (**missing)[MODNET_HASH_HEX + 1], size_t *nmissing, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[112];
    unsigned char *resp = NULL;
    size_t rlen = 0;
    wchar_t *headers;
    mn_req q;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (held) *held = 0;
    if (missing) *missing = NULL;
    if (nmissing) *nmissing = 0;
    if (!modnet_valid_hash(hash) || !manifest || !len || !held || !missing || !nmissing) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/unit/%s/begin", hash);
    /* The body is the manifest, so its SHA-256 is the unit's hash. */
    if (!(headers = mn_sign(signer, "POST", route, hash, r))) return mn_end(r, t0, r->code ? r->code : MODNET_E_ARG);
    memset(&q, 0, sizeof q);
    q.verb = L"POST";
    q.route = route;
    q.content_type = "application/json";
    q.body = (const unsigned char *)manifest;
    q.body_len = len;
    q.headers = headers;
    q.max_response = MN_SMALL_BODY * 64;
    code = mn_exchange(&q, &resp, &rlen, io, r);
    free(headers);
    if (code == MODNET_OK && r->status != 200) code = mn_status_fail(r, resp, rlen, "begin");
    else if (code == MODNET_OK) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *h = root && root->type == MPJ_OBJ ? mpj_get(root, "held") : NULL;
        if (h && h->type == MPJ_BOOL && h->b) *held = 1;
        else if (!root || !mn_hash_list(root, "missing", missing, nmissing) || !*nmissing)
            code = mn_fail(r, MODNET_E_PROTOCOL, "begin: the answer says neither held nor missing");
        mpj_free(root);
    }
    free(resp);
    return mn_end(r, t0, code);
}

void modnet_begin_units_free(modnet_begin_unit_out *out, size_t n)
{
    size_t i;
    if (!out) return;
    for (i = 0; i < n; i++) {
        free(out[i].missing);
        free(out[i].why);
    }
    if (n) memset(out, 0, n * sizeof *out);
}

int modnet_begin_units(const modnet_begin_item *items, size_t n, const modnet_signer *signer,
                       modnet_begin_unit_out *out, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    double t0;
    size_t at = 0, i;
    int code = MODNET_OK;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (n && (!items || !out)) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    if (out && n) memset(out, 0, n * sizeof *out);
    for (i = 0; i < n; i++) {
        size_t mlen = items[i].manifest ? (items[i].len ? items[i].len : strlen(items[i].manifest)) : 0;
        if (!modnet_valid_hash(items[i].hash) || !items[i].manifest || !mlen)
            return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "bad unit begin item"));
    }
    while (at < n && code == MODNET_OK) {
        mn_buf body = {0};
        size_t batch = 0;
        char body_sha[MODNET_HASH_HEX + 1];
        wchar_t *headers = NULL;
        unsigned char *resp = NULL;
        size_t rlen = 0;
        mn_req q;
        mn_puts(&body, "{\"units\":[");
        while (at + batch < n && batch < MODNET_BEGIN_BATCH_MAX) {
            const modnet_begin_item *it = &items[at + batch];
            size_t mlen = it->len ? it->len : strlen(it->manifest);
            /* Conservative escaped-JSON estimate; always allow at least 1 unit per request. */
            size_t est = mlen + (mlen >> 2) + 128;
            if (batch > 0 && body.n + est > MODNET_BEGIN_BATCH_BYTES) break;
            if (batch > 0) mn_put(&body, ",", 1);
            mn_puts(&body, "{\"hash\":\"");
            mn_put(&body, it->hash, MODNET_HASH_HEX);
            mn_puts(&body, "\",\"manifest\":");
            mn_put_json_string_n(&body, it->manifest, mlen);
            mn_put(&body, "}", 1);
            batch++;
            if (body.n >= MODNET_BEGIN_BATCH_BYTES) break;
        }
        mn_puts(&body, "]}");
        if (body.bad) { free(body.p); code = mn_fail(r, MODNET_E_NOMEM, NULL); break; }
        sh_mb_sha256_hex(body.p, body.n, body_sha);
        if (!(headers = mn_sign(signer, "POST", "/mods/units/begin", body_sha, r))) {
            free(body.p);
            code = r->code ? r->code : MODNET_E_ARG;
            break;
        }
        memset(&q, 0, sizeof q);
        q.verb = L"POST";
        q.route = "/mods/units/begin";
        q.content_type = "application/json";
        q.body = (const unsigned char *)body.p;
        q.body_len = body.n;
        q.headers = headers;
        q.receive_ms = 60000;
        q.max_response = 64ull << 20;
        code = mn_exchange(&q, &resp, &rlen, io, r);
        free(headers);
        free(body.p);
        if (code == MODNET_OK && (r->status == 404 || r->status == 405 || r->status == 501)) {
            code = mn_fail(r, MODNET_E_NOT_FOUND, "batch begin route not available (HTTP %d)", r->status);
        } else if (code == MODNET_OK && r->status != 200) {
            code = mn_status_fail(r, resp, rlen, "begin");
        } else if (code == MODNET_OK) {
            mpj *root = mpj_parse_decoded((const char *)resp, rlen, 0);
            const mpj *uobj = root && root->type == MPJ_OBJ ? mpj_get(root, "units") : NULL;
            if (!uobj || uobj->type != MPJ_OBJ)
                code = mn_fail(r, MODNET_E_PROTOCOL, "begin: the answer has no units object");
            for (i = 0; code == MODNET_OK && i < batch; i++) {
                const mpj *e = mpj_get(uobj, items[at + i].hash);
                const mpj *hv, *rm, *rf, *wv;
                if (!e || e->type != MPJ_OBJ) {
                    code = mn_fail(r, MODNET_E_PROTOCOL, "begin: the answer leaves out a unit");
                    break;
                }
                hv = mpj_get(e, "held");
                rm = mpj_get(e, "removed");
                rf = mpj_get(e, "refused");
                wv = mpj_get(e, "why");
                if (!wv || wv->type != MPJ_STR) wv = mpj_get(e, "error");
                if (!wv || wv->type != MPJ_STR) wv = mpj_get(e, "message");
                if (rm && rm->type == MPJ_BOOL && rm->b) {
                    out[at + i].removed = 1;
                    if (wv && wv->type == MPJ_STR) out[at + i].why = mn_clean_ascii_str(wv->text);
                } else if (rf && rf->type == MPJ_BOOL && rf->b) {
                    out[at + i].refused = 1;
                    if (wv && wv->type == MPJ_STR) out[at + i].why = mn_clean_ascii_str(wv->text);
                } else if (hv && hv->type == MPJ_BOOL && hv->b) {
                    out[at + i].held = 1;
                } else if (!mn_hash_list(e, "missing", &out[at + i].missing, &out[at + i].nmissing) ||
                           !out[at + i].nmissing) {
                    code = mn_fail(r, MODNET_E_PROTOCOL, "begin: a unit says neither held nor missing");
                    break;
                }
            }
            mpj_free(root);
        }
        free(resp);
        at += batch;
    }
    if (code != MODNET_OK && out) modnet_begin_units_free(out, n);
    return mn_end(r, t0, code);
}

int modnet_put_unit_archive_bytes(const char *hash, const void *bytes, size_t size, const char *sha256_hex,
                                  const modnet_signer *signer, int *held, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[112], sha[MODNET_HASH_HEX + 1];
    unsigned char *resp = NULL;
    size_t rlen = 0;
    wchar_t *headers;
    mn_req q;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (held) *held = 0;
    if (!modnet_valid_hash(hash) || !bytes || !size || (unsigned long long)size > MODNET_ONE_REQUEST_MAX)
        return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    if (sha256_hex) {
        if (!modnet_valid_hash(sha256_hex)) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "bad archive hash"));
        memcpy(sha, sha256_hex, MODNET_HASH_HEX + 1);
    } else {
        sh_mb_sha256_hex(bytes, size, sha);
    }
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/unit/%s/archive", hash);
    if (!(headers = mn_sign(signer, "PUT", route, sha, r))) return mn_end(r, t0, r->code ? r->code : MODNET_E_ARG);
    memset(&q, 0, sizeof q);
    q.verb = L"PUT";
    q.route = route;
    q.content_type = MODNET_ARCHIVE_TYPE;
    q.body = (const unsigned char *)bytes;
    q.body_len = size;
    q.headers = headers;
    q.receive_ms = MN_COMPLETE_MS;
    q.progress_upload = 1;
    q.max_response = MN_SMALL_BODY * 64;
    code = mn_exchange(&q, &resp, &rlen, io, r);
    free(headers);
    if (code == MODNET_OK && r->status != 200 && r->status != 201) code = mn_status_fail(r, resp, rlen, "archive");
    else if (code == MODNET_OK) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *hv = root && root->type == MPJ_OBJ ? mpj_get(root, "held") : NULL;
        if (held) *held = hv && hv->type == MPJ_BOOL && hv->b;
        r->created = r->status == 201;
        mpj_free(root);
    }
    free(resp);
    return mn_end(r, t0, code);
}

int modnet_put_unit_archive(const char *hash, const char *path, unsigned long long size, const modnet_signer *signer,
                            int *held, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[112], sha[MODNET_HASH_HEX + 1];
    unsigned long long got = 0;
    unsigned char *resp = NULL;
    size_t rlen = 0;
    wchar_t *headers, *wpath;
    HANDLE h;
    mn_req q;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (held) *held = 0;
    if (!modnet_valid_hash(hash) || !path || !size || size > MODNET_ONE_REQUEST_MAX) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    if (!sh_mb_sha256_file(path, &got, sha) || got != size) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "the unit archive cannot be read"));
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/unit/%s/archive", hash);
    if (!(headers = mn_sign(signer, "PUT", route, sha, r))) return mn_end(r, t0, r->code ? r->code : MODNET_E_ARG);
    wpath = sh_mb_wpath(path);
    h = wpath ? CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL)
              : INVALID_HANDLE_VALUE;
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) { free(headers); return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "the unit archive cannot be opened")); }
    memset(&q, 0, sizeof q);
    q.verb = L"PUT";
    q.route = route;
    q.content_type = MODNET_ARCHIVE_TYPE;
    q.body_file = h;
    q.body_len = (size_t)size;
    q.headers = headers;
    q.receive_ms = MN_COMPLETE_MS;   /* the store reads the archive back to check it before it answers */
    q.max_response = MN_SMALL_BODY * 64;
    code = mn_exchange(&q, &resp, &rlen, io, r);
    CloseHandle(h);
    free(headers);
    if (code == MODNET_OK && r->status != 200 && r->status != 201) code = mn_status_fail(r, resp, rlen, "archive");
    else if (code == MODNET_OK) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *hv = root && root->type == MPJ_OBJ ? mpj_get(root, "held") : NULL;
        if (held) *held = hv && hv->type == MPJ_BOOL && hv->b;
        r->created = r->status == 201;
        mpj_free(root);
    }
    free(resp);
    return mn_end(r, t0, code);
}

/* The SHA-256 of `len` bytes of `h` from `off` (the file pointer moves). 1 when every byte was read. */
static int mn_file_range_sha(HANDLE h, unsigned long long off, unsigned long long len, char out[MODNET_HASH_HEX + 1])
{
    sh_sha256 s;
    LARGE_INTEGER at;
    unsigned char *buf = (unsigned char *)malloc(MN_CHUNK);
    if (!buf) return 0;
    at.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h, at, NULL, FILE_BEGIN)) { free(buf); return 0; }
    sh_sha256_init(&s);
    while (len) {
        DWORD want = (DWORD)(len > MN_CHUNK ? MN_CHUNK : len), rd = 0;
        if (!ReadFile(h, buf, want, &rd, NULL) || rd != want) { free(buf); return 0; }
        sh_sha256_update(&s, buf, rd);
        len -= rd;
    }
    free(buf);
    sh_sha256_hex(&s, out, MODNET_HASH_HEX);
    return 1;
}

typedef struct mn_part_task {
    unsigned long long part_num;
    unsigned long long off, len;
    char route[128];
    wchar_t *extra;
    unsigned long long done;
} mn_part_task;

typedef struct mn_part_pool {
    const wchar_t *wpath;
    mn_part_task *tasks;
    size_t ntasks;
    unsigned long long total_bytes;
    unsigned long long high_done;
    const modnet_io *outer;
    CRITICAL_SECTION lock;
    volatile LONG next;
    volatile LONG stop;
    int err_code;
    int err_status;
    int err_offline;
    unsigned long long err_retry_ms, err_qused, err_qlimit;
    char *err_msg;
    unsigned long long sent, received;
    unsigned requests, parts_sent;
} mn_part_pool;

typedef struct mn_part_slot {
    mn_part_pool *pool;
    size_t idx;
} mn_part_slot;

static void mn_part_progress(void *context, unsigned long long done, unsigned long long total)
{
    mn_part_slot *s = (mn_part_slot *)context;
    mn_part_pool *p = s->pool;
    unsigned long long sum = 0;
    size_t i;
    (void)total;
    if (!p->outer || !p->outer->progress || !p->total_bytes) return;
    EnterCriticalSection(&p->lock);
    if (done > p->tasks[s->idx].len) done = p->tasks[s->idx].len;
    if (done > p->tasks[s->idx].done) {
        p->tasks[s->idx].done = done;
        for (i = 0; i < p->ntasks; i++) sum += p->tasks[i].done;
        if (sum > p->total_bytes) sum = p->total_bytes;
        if (sum > p->high_done) p->high_done = sum;
        else sum = p->high_done;
        p->outer->progress(p->outer->context, sum, p->total_bytes);
    }
    LeaveCriticalSection(&p->lock);
}

static DWORD WINAPI mn_part_worker(LPVOID context)
{
    mn_part_pool *p = (mn_part_pool *)context;
    HANDLE th = CreateFileW(p->wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (th == INVALID_HANDLE_VALUE) {
        EnterCriticalSection(&p->lock);
        if (p->err_code == MODNET_OK) {
            p->err_code = MODNET_E_ARG;
            p->err_msg = _strdup("the file cannot be opened");
        }
        InterlockedExchange(&p->stop, 1);
        LeaveCriticalSection(&p->lock);
        return 0;
    }
    for (;;) {
        LONG idx = InterlockedIncrement(&p->next) - 1;
        mn_part_task *task;
        mn_part_slot slot;
        modnet_io pio;
        modnet_result pr;
        mn_req q;
        unsigned char *resp = NULL;
        size_t rlen = 0;
        int code;
        if (idx < 0 || (size_t)idx >= p->ntasks || InterlockedCompareExchange(&p->stop, 0, 0)) break;
        task = &p->tasks[idx];
        slot.pool = p;
        slot.idx = (size_t)idx;
        memset(&pio, 0, sizeof pio);
        if (p->outer) pio.cancel = p->outer->cancel;
        pio.progress = mn_part_progress;
        pio.context = &slot;
        memset(&pr, 0, sizeof pr);
        memset(&q, 0, sizeof q);
        q.verb = L"PUT";
        q.route = task->route;
        q.content_type = "application/octet-stream";
        q.body_file = th;
        q.body_offset = task->off;
        q.body_len = (size_t)task->len;
        q.headers = task->extra;
        q.max_response = MN_SMALL_BODY;
        code = mn_exchange(&q, &resp, &rlen, &pio, &pr);
        if (code == MODNET_OK && pr.status != 200) code = mn_status_fail(&pr, resp, rlen, "part");
        free(resp);
        EnterCriticalSection(&p->lock);
        p->sent += pr.sent;
        p->received += pr.received;
        p->requests += pr.requests;
        if (code == MODNET_OK) {
            p->parts_sent++;
            if (task->len > task->done) task->done = task->len;
        } else {
            if (p->err_code == MODNET_OK) {
                p->err_code = code;
                p->err_status = pr.status;
                p->err_offline = pr.offline;
                p->err_retry_ms = pr.retry_after_ms;
                p->err_qused = pr.quota_used;
                p->err_qlimit = pr.quota_limit;
                p->err_msg = pr.message && pr.message[0] ? _strdup(pr.message) : NULL;
            }
            InterlockedExchange(&p->stop, 1);
        }
        LeaveCriticalSection(&p->lock);
    }
    CloseHandle(th);
    return 0;
}

int modnet_put_blob(const char *sha, const char *path, unsigned long long size, const modnet_signer *signer,
                    const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[128], body[64];
    unsigned char *resp = NULL;
    size_t rlen = 0, ntasks = 0, i;
    unsigned long long part_size = 0, parts = 0, total_to_send = 0;
    unsigned char *have = NULL;
    mn_part_task *tasks = NULL;
    wchar_t *wpath;
    HANDLE h;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (!modnet_valid_hash(sha) || !path || !size) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    _snprintf_s(body, sizeof body, _TRUNCATE, "{\"size\":%llu}", size);
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/blob/%s/parts", sha);
    code = mn_signed_post(route, body, strlen(body), signer, 0, &resp, &rlen, io, r);
    if (code == MODNET_OK && r->status != 200 && r->status != 201) code = mn_status_fail(r, resp, rlen, "parts");
    else if (code == MODNET_OK) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *ps = root ? mpj_get(root, "partSize") : NULL, *pn = root ? mpj_get(root, "parts") : NULL,
                  *hv = root ? mpj_get(root, "have") : NULL;
        if (!ps || !mpj_is_num(ps) || !pn || !mpj_is_num(pn) || mpj_int(ps) <= 0 || mpj_int(pn) <= 0 ||
            (unsigned long long)mpj_int(pn) != (size + (unsigned long long)mpj_int(ps) - 1) / (unsigned long long)mpj_int(ps))
            code = mn_fail(r, MODNET_E_PROTOCOL, "parts: the answer is not an upload session");
        else {
            part_size = (unsigned long long)mpj_int(ps);
            parts = (unsigned long long)mpj_int(pn);
            have = calloc((size_t)parts + 1, 1);
            if (!have) code = mn_fail(r, MODNET_E_NOMEM, NULL);
            for (int k = 0; have && hv && hv->type == MPJ_ARR && k < hv->n; k++) {
                long long n = mpj_int(hv->items[k]);
                if (n >= 1 && (unsigned long long)n <= parts) have[n] = 1;
            }
        }
        mpj_free(root);
    }
    free(resp);
    resp = NULL;
    if (code != MODNET_OK) { free(have); return mn_end(r, t0, code); }
    wpath = sh_mb_wpath(path);
    h = wpath ? CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL)
              : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE) { free(wpath); free(have); return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "the file cannot be opened")); }
    tasks = (mn_part_task *)calloc((size_t)parts, sizeof *tasks);
    if (!tasks) { CloseHandle(h); free(wpath); free(have); return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL)); }
    /* Pre-hash and pre-sign every needed part in ascending order before parallel upload. */
    for (unsigned long long n = 1; code == MODNET_OK && n <= parts; n++) {
        unsigned long long off = (n - 1) * part_size, len = n < parts ? part_size : size - off;
        char part_sha[MODNET_HASH_HEX + 1];
        wchar_t *sig;
        if (have[n]) continue;
        if (mn_cancelled(io)) { code = mn_fail(r, MODNET_E_CANCELLED, NULL); break; }
        _snprintf_s(tasks[ntasks].route, sizeof tasks[ntasks].route, _TRUNCATE, "/mods/blob/%s/parts/%llu", sha, n);
        if (!mn_file_range_sha(h, off, len, part_sha)) { code = mn_fail(r, MODNET_E_ARG, "the file cannot be read"); break; }
        if (!(sig = mn_sign(signer, "PUT", tasks[ntasks].route, part_sha, r))) { code = r->code ? r->code : MODNET_E_ARG; break; }
        tasks[ntasks].extra = sh_wtextf(L"X-Blob-Size: %llu\r\n%s", size, sig);
        free(sig);
        if (!tasks[ntasks].extra) { code = mn_fail(r, MODNET_E_NOMEM, NULL); break; }
        tasks[ntasks].part_num = n;
        tasks[ntasks].off = off;
        tasks[ntasks].len = len;
        total_to_send += len;
        ntasks++;
    }
    CloseHandle(h);
    free(have);
    if (code == MODNET_OK && ntasks > 0) {
        mn_part_pool pool;
        HANDLE threads[MN_BLOB_PART_THREADS];
        DWORD started = 0, t, want_threads = 1;
        if (ntasks > 1 && (total_to_send >= (1ull << 20) || ntasks >= MN_BLOB_PART_THREADS))
            want_threads = ntasks < MN_BLOB_PART_THREADS ? (DWORD)ntasks : MN_BLOB_PART_THREADS;
        memset(&pool, 0, sizeof pool);
        pool.wpath = wpath;
        pool.tasks = tasks;
        pool.ntasks = ntasks;
        pool.total_bytes = total_to_send;
        pool.outer = io;
        pool.err_code = MODNET_OK;
        InitializeCriticalSection(&pool.lock);
        if (want_threads > 1) {
            for (t = 0; t < want_threads; t++) {
                threads[started] = CreateThread(NULL, 0, mn_part_worker, &pool, 0, NULL);
                if (threads[started]) started++;
            }
        }
        if (!started) (void)mn_part_worker(&pool);
        else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
        for (t = 0; t < started; t++) CloseHandle(threads[t]);
        DeleteCriticalSection(&pool.lock);
        r->sent += pool.sent;
        r->received += pool.received;
        r->requests += pool.requests;
        r->parts += pool.parts_sent;
        if (pool.err_code != MODNET_OK) {
            code = pool.err_code;
            if (pool.err_status) r->status = pool.err_status;
            if (pool.err_offline) r->offline = 1;
            if (pool.err_retry_ms) r->retry_after_ms = pool.err_retry_ms;
            if (pool.err_qused) r->quota_used = pool.err_qused;
            if (pool.err_qlimit) r->quota_limit = pool.err_qlimit;
            if (pool.err_msg) mn_message(r, pool.err_msg);
            else r->message = modnet_code_text(code);
        }
    }
    for (i = 0; i < ntasks; i++) free(tasks[i].extra);
    free(tasks);
    free(wpath);
    if (code != MODNET_OK) return mn_end(r, t0, code);
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/blob/%s/complete", sha);
    code = mn_signed_post(route, body, strlen(body), signer, MN_COMPLETE_MS, &resp, &rlen, io, r);
    if (code == MODNET_OK && r->status != 200 && r->status != 201) code = mn_status_fail(r, resp, rlen, "complete");
    free(resp);
    return mn_end(r, t0, code);
}

int modnet_complete_unit(const char *hash, const modnet_signer *signer, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[112];
    unsigned char *resp = NULL;
    size_t rlen = 0;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (!modnet_valid_hash(hash)) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/unit/%s/complete", hash);
    code = mn_signed_post(route, "", 0, signer, 0, &resp, &rlen, io, r);
    if (code == MODNET_OK && r->status != 201 && r->status != 200) code = mn_status_fail(r, resp, rlen, "complete");
    free(resp);
    return mn_end(r, t0, code);
}

int modnet_map_claim(const char *ref, const char *const *units, size_t n, const char *secret, long long rev,
                     const modnet_signer *signer, long long *rev_out, char (**removed)[MODNET_HASH_HEX + 1],
                     size_t *nremoved, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    mn_hashset set = {0};
    mn_buf body = {0};
    unsigned char *resp = NULL;
    size_t rlen = 0, i;
    double t0;
    int code;
    char num[32];
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (rev_out) *rev_out = -1;
    if (removed) *removed = NULL;
    if (nremoved) *nremoved = 0;
    if (!modnet_valid_ref(ref) || (n && !units) || !modnet_valid_hash(secret) || rev < 1 || !rev_out || !removed || !nremoved)
        return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    for (i = 0; i < n; i++) {
        if (!modnet_valid_hash(units[i])) { free(set.v); return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "bad unit hash")); }
        if (!mn_set_has(&set, units[i]) && !mn_set_add(&set, units[i])) { free(set.v); return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL)); }
    }
    mn_puts(&body, "{\"ref\":");
    mn_put_json_string(&body, ref);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"rev\":%lld", rev);
    mn_puts(&body, num);
    mn_puts(&body, ",\"secret\":\"");
    mn_puts(&body, secret);
    mn_puts(&body, "\",\"units\":[");
    for (i = 0; i < (size_t)set.n; i++) {
        if (i) mn_puts(&body, ",");
        mn_puts(&body, "\"");
        mn_put(&body, set.v[i], MODNET_HASH_HEX);
        mn_puts(&body, "\"");
    }
    mn_puts(&body, "]}");
    free(set.v);
    if (body.bad) { free(body.p); return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL)); }
    code = mn_signed_post("/mods/map/claim", body.p, body.n, signer, 0, &resp, &rlen, io, r);
    SecureZeroMemory(body.p, body.n);
    free(body.p);
    if (code == MODNET_OK) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *rv = root && root->type == MPJ_OBJ ? mpj_get(root, "rev") : NULL;
        if (r->status == 200 || r->status == 201 || r->status == 451) {
            /* 451: the claim holds every unit but the removed ones. */
            if (!rv || !mpj_is_num(rv) || (r->status == 451 && !mn_hash_list(root, "removed", removed, nremoved)))
                code = r->status == 451 ? mn_status_fail(r, resp, rlen, "claim") : mn_fail(r, MODNET_E_PROTOCOL, "claim: the answer has no rev");
            else { *rev_out = mpj_int(rv); r->created = r->status == 201; }
        } else {
            if (r->status == 409 && rv && mpj_is_num(rv)) *rev_out = mpj_int(rv);
            code = mn_status_fail(r, resp, rlen, "claim");
        }
        mpj_free(root);
    }
    if (resp) { SecureZeroMemory(resp, rlen); free(resp); }
    return mn_end(r, t0, code);
}

int modnet_map_release(const char *ref, const char *secret, long long rev, const modnet_signer *signer, long long *rev_out,
                       const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    mn_buf body = {0};
    unsigned char *resp = NULL;
    size_t rlen = 0;
    double t0;
    int code;
    char num[32];
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (rev_out) *rev_out = -1;
    if (!modnet_valid_ref(ref) || !modnet_valid_hash(secret) || rev < 1) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    mn_puts(&body, "{\"ref\":");
    mn_put_json_string(&body, ref);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"rev\":%lld", rev);
    mn_puts(&body, num);
    mn_puts(&body, ",\"secret\":\"");
    mn_puts(&body, secret);
    mn_puts(&body, "\"}");
    if (body.bad) { free(body.p); return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL)); }
    code = mn_signed_post("/mods/map/release", body.p, body.n, signer, 0, &resp, &rlen, io, r);
    SecureZeroMemory(body.p, body.n);
    free(body.p);
    if (code == MODNET_OK && r->status != 204) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *rv = root && root->type == MPJ_OBJ ? mpj_get(root, "rev") : NULL;
        if (r->status == 409 && rv && mpj_is_num(rv) && rev_out) *rev_out = mpj_int(rv);
        mpj_free(root);
        code = mn_status_fail(r, resp, rlen, "release");
    }
    free(resp);
    return mn_end(r, t0, code);
}

static int mn_hash_cmp(const void *a, const void *b) { return memcmp(a, b, MODNET_HASH_HEX); }

int modnet_units_digest(const char *const *units, size_t n, char out[MODNET_HASH_HEX + 1])
{
    char (*v)[MODNET_HASH_HEX + 1] = n ? calloc(n, sizeof *v) : NULL;
    sh_sha256 s;
    size_t i, k = 0, wrote = 0;
    out[0] = 0;
    if (n && !v) return 0;
    for (i = 0; i < n; i++) {
        if (!modnet_valid_hash(units[i])) { free(v); return 0; }
        memcpy(v[k++], units[i], MODNET_HASH_HEX + 1);
    }
    if (k) qsort(v, k, sizeof *v, mn_hash_cmp);
    sh_sha256_init(&s);
    for (i = 0; i < k; i++) {
        if (i && !memcmp(v[i], v[i - 1], MODNET_HASH_HEX)) continue;
        if (wrote++) sh_sha256_update(&s, "\n", 1);
        sh_sha256_update(&s, v[i], MODNET_HASH_HEX);
    }
    free(v);
    sh_sha256_hex(&s, out, MODNET_HASH_HEX);
    return 1;
}

void modnet_claim_info_free(modnet_claim_info *info)
{
    if (!info) return;
    free(info->units);
    memset(info, 0, sizeof *info);
}

/* `ref` for a query: unreserved characters as they are, every other byte %XX. */
static void mn_put_query(mn_buf *b, const char *ref)
{
    static const char hexd[] = "0123456789ABCDEF";
    for (; *ref; ref++) {
        unsigned char c = (unsigned char)*ref;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.' ||
            c == '~') mn_put(b, (const char *)&c, 1);
        else {
            char e[3] = { '%', hexd[c >> 4], hexd[c & 15] };
            mn_put(b, e, 3);
        }
    }
}

int modnet_map_claim_read(const char *ref, const char *secret, const modnet_signer *signer, modnet_claim_info *info,
                          const modnet_io *io, modnet_result *r)
{
    /* SHA-256 of the empty body: a GET is signed over its path with query and no bytes */
    static const char EMPTY_SHA[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    modnet_result local;
    mn_buf route = {0};
    unsigned char *resp = NULL;
    size_t rlen = 0;
    wchar_t *sig, *headers;
    mn_req q;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (info) memset(info, 0, sizeof *info);
    if (!info || !modnet_valid_ref(ref) || !modnet_valid_hash(secret)) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    mn_puts(&route, "/mods/map/claim?ref=");
    mn_put_query(&route, ref);
    if (route.bad) { free(route.p); return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL)); }
    if (!(sig = mn_sign(signer, "GET", route.p, EMPTY_SHA, r))) { free(route.p); return mn_end(r, t0, r->code ? r->code : MODNET_E_ARG); }
    headers = sh_wtextf(L"X-Claim-Secret: %S\r\n%s", secret, sig);
    free(sig);
    if (!headers) { free(route.p); return mn_end(r, t0, mn_fail(r, MODNET_E_NOMEM, NULL)); }
    memset(&q, 0, sizeof q);
    q.verb = L"GET";
    q.route = route.p;
    q.headers = headers;
    q.max_response = MN_SMALL_BODY * 64;
    code = mn_exchange(&q, &resp, &rlen, io, r);
    SecureZeroMemory(headers, wcslen(headers) * sizeof *headers);
    free(headers);
    free(route.p);
    if (code == MODNET_OK && r->status != 200) code = mn_status_fail(r, resp, rlen, "claim read");
    else if (code == MODNET_OK) {
        mpj *root = mpj_parse((const char *)resp, rlen);
        const mpj *rv = root && root->type == MPJ_OBJ ? mpj_get(root, "rev") : NULL;
        const mpj *st = rv ? mpj_get(root, "state") : NULL, *dg = rv ? mpj_get(root, "digest") : NULL;
        const mpj *un = rv ? mpj_get(root, "units") : NULL;
        if (!rv || !mpj_is_num(rv) || mpj_int(rv) < 0 || !st || st->type != MPJ_STR ||
            (!mpj_str_is(st, "active") && !mpj_str_is(st, "released")))
            code = mn_fail(r, MODNET_E_PROTOCOL, "claim read: the answer is not a claim");
        else {
            info->rev = mpj_int(rv);
            info->active = mpj_str_is(st, "active");
            if (un && !mn_hash_list(root, "units", &info->units, &info->nunits))
                code = mn_fail(r, MODNET_E_PROTOCOL, "claim read: the answer's units are not hashes");
            else if (un) {
                const char **list = info->nunits ? (const char **)calloc(info->nunits, sizeof *list) : NULL;
                size_t i;
                info->has_units = 1;
                for (i = 0; list && i < info->nunits; i++) list[i] = info->units[i];
                if ((info->nunits && !list) || !modnet_units_digest(list, info->nunits, info->digest))
                    code = mn_fail(r, MODNET_E_NOMEM, NULL);
                free((void *)list);
            }
            if (code == MODNET_OK && !info->has_units) {
                if (!dg || dg->type != MPJ_STR || !modnet_valid_hash(dg->text))
                    code = mn_fail(r, MODNET_E_PROTOCOL, "claim read: the answer has neither units nor digest");
                else memcpy(info->digest, dg->text, MODNET_HASH_HEX + 1);
            }
            if (code != MODNET_OK) modnet_claim_info_free(info);
        }
        mpj_free(root);
    }
    free(resp);
    return mn_end(r, t0, code);
}

static SRWLOCK g_job_lock = SRWLOCK_INIT;
static int     g_job_running;
static volatile long g_job_cancel;
static HANDLE  g_job_idle;            /* manual-reset, signalled while idle */
static char    g_job_name[64];
static modnet_job_fn      g_job_run;
static modnet_job_done_fn g_job_done;
static modnet_progress_fn g_job_progress;
static void   *g_job_progress_ctx, *g_job_ctx;

static DWORD WINAPI mn_job_thread(LPVOID unused)
{
    modnet_io io;
    int result;
    (void)unused;
    io.cancel = &g_job_cancel;
    io.progress = g_job_progress;
    io.context = g_job_progress_ctx;
    result = g_job_run(g_job_ctx, &io);
    if (g_job_done) g_job_done(g_job_ctx, result);
    AcquireSRWLockExclusive(&g_job_lock);
    g_job_running = 0;
    g_job_name[0] = 0;
    SetEvent(g_job_idle);
    ReleaseSRWLockExclusive(&g_job_lock);
    return 0;
}

int modnet_job_start(const char *name, modnet_job_fn run, modnet_job_done_fn done,
                     modnet_progress_fn progress, void *progress_context, void *context)
{
    HANDLE t;
    if (!run) return -1;
    AcquireSRWLockExclusive(&g_job_lock);
    if (g_job_running) { ReleaseSRWLockExclusive(&g_job_lock); return 0; }
    if (!g_job_idle) g_job_idle = CreateEventW(NULL, TRUE, TRUE, NULL);
    if (!g_job_idle) { ReleaseSRWLockExclusive(&g_job_lock); return -1; }
    g_job_running = 1;
    InterlockedExchange(&g_job_cancel, 0);
    strncpy_s(g_job_name, sizeof g_job_name, name ? name : "job", _TRUNCATE);
    g_job_run = run;
    g_job_done = done;
    g_job_progress = progress;
    g_job_progress_ctx = progress_context;
    g_job_ctx = context;
    ResetEvent(g_job_idle);
    t = CreateThread(NULL, 0, mn_job_thread, NULL, 0, NULL);
    if (!t) {
        g_job_running = 0;
        g_job_name[0] = 0;
        SetEvent(g_job_idle);
        ReleaseSRWLockExclusive(&g_job_lock);
        return -1;
    }
    CloseHandle(t);
    ReleaseSRWLockExclusive(&g_job_lock);
    return 1;
}

int modnet_job_cancel(void)
{
    int running;
    AcquireSRWLockShared(&g_job_lock);
    running = g_job_running;
    if (running) InterlockedExchange(&g_job_cancel, 1);
    ReleaseSRWLockShared(&g_job_lock);
    return running;
}

int modnet_job_busy(char *name, size_t cap)
{
    int running;
    AcquireSRWLockShared(&g_job_lock);
    running = g_job_running;
    if (name && cap) strncpy_s(name, cap, running ? g_job_name : "", _TRUNCATE);
    ReleaseSRWLockShared(&g_job_lock);
    return running;
}

int modnet_job_wait(unsigned timeout_ms)
{
    HANDLE ev;
    AcquireSRWLockShared(&g_job_lock);
    ev = g_job_idle;
    ReleaseSRWLockShared(&g_job_lock);
    if (!ev) return 1;
    return WaitForSingleObject(ev, timeout_ms) == WAIT_OBJECT_0;
}

/* ------------------------------------------------------------ account and Workshop ---- */

static long long mn_time_now(void) { return (long long)time(NULL); }
static long long (*volatile g_clock)(void) = mn_time_now;
void modnet_set_clock(long long (*now)(void)) { g_clock = now ? now : mn_time_now; }
long long modnet_unix_now(void) { return g_clock(); }

static int mn_request_bytes(const char *method, const char *route, const char *content_type, const void *body,
                            size_t len, const modnet_signer *signer, unsigned timeout_ms, int progress_upload,
                            char **resp, size_t *rlen, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char sha[MODNET_HASH_HEX + 1], ts[24];
    wchar_t *headers = NULL;
    unsigned char *answer = NULL;
    size_t got = 0;
    mn_req q;
    double t0;
    int code, has_body;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (resp) *resp = NULL;
    if (rlen) *rlen = 0;
    has_body = method && (!strcmp(method, "POST") || !strcmp(method, "PUT"));
    if (!method || (!has_body && strcmp(method, "GET") && strcmp(method, "DELETE")) || !route || route[0] != '/' || !resp || (len && !body) ||
        (!has_body && len) || (has_body && (!content_type || !content_type[0])))
        return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    if (signer) {
        sh_mb_sha256_hex(body ? body : "", len, sha);
        _snprintf_s(ts, sizeof ts, _TRUNCATE, "%lld", modnet_unix_now());
        if (!signer->sign || !signer->sign(signer->context, method, route, ts, sha, &headers) || !headers) {
            free(headers);
            return mn_end(r, t0, mn_fail(r, MODNET_E_KEY, "the publishing key could not sign the request"));
        }
    }
    memset(&q, 0, sizeof q);
    q.verb = !strcmp(method, "POST") ? L"POST" : !strcmp(method, "PUT") ? L"PUT" :
             !strcmp(method, "DELETE") ? L"DELETE" : L"GET";
    q.route = route;
    q.content_type = has_body ? content_type : NULL;
    q.body = (const unsigned char *)(body ? body : "");
    q.body_len = len;
    q.headers = headers;
    q.receive_ms = timeout_ms;
    q.progress_upload = progress_upload;
    q.max_response = MN_SMALL_BODY * 256;
    code = mn_exchange(&q, &answer, &got, io, r);
    free(headers);
    if (code == MODNET_OK && (r->status < 200 || r->status >= 300)) code = mn_status_fail(r, answer, got, route);
    if (code == MODNET_OK) {
        *resp = (char *)answer;
        if (rlen) *rlen = got;
        answer = NULL;
    }
    free(answer);
    return mn_end(r, t0, code);
}

int modnet_json(const char *method, const char *route, const char *body, size_t len, const modnet_signer *signer,
                unsigned timeout_ms, char **resp, size_t *rlen, const modnet_io *io, modnet_result *r)
{
    int has_body = method && (!strcmp(method, "POST") || !strcmp(method, "PUT"));
    return mn_request_bytes(method, route, has_body ? "application/json" : NULL, body, len, signer, timeout_ms, 0,
                            resp, rlen, io, r);
}

int modnet_post_bytes(const char *route, const char *content_type, const void *body, size_t len,
                      const modnet_signer *signer, unsigned timeout_ms, char **resp, size_t *rlen,
                      const modnet_io *io, modnet_result *r)
{
    return mn_request_bytes("POST", route, content_type, body, len, signer, timeout_ms, 1, resp, rlen, io, r);
}

static unsigned mn_u16(const unsigned char *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static unsigned long mn_u32(const unsigned char *p)
{
    return (unsigned long)p[0] | (unsigned long)p[1] << 8 | (unsigned long)p[2] << 16 | (unsigned long)p[3] << 24;
}

/* Bytes [from, from + n) of the unit's archive into *out (malloc'd, *got bytes). */
static int mn_archive_range(const char *route, unsigned long long from, unsigned long long n, unsigned char **out,
                            size_t *got, const modnet_io *io, modnet_result *r)
{
    wchar_t *range = sh_wtextf(L"Range: bytes=%llu-%llu\r\n", from, from + n - 1);
    mn_req q;
    int code;
    if (!range) return mn_fail(r, MODNET_E_NOMEM, NULL);
    memset(&q, 0, sizeof q);
    q.verb = L"GET";
    q.route = route;
    q.headers = range;
    q.max_response = n + MN_SMALL_BODY;   /* a store that ignores the range and sends the whole archive is refused */
    code = mn_exchange(&q, out, got, io, r);
    free(range);
    if (code == MODNET_OK && r->status != 206 && r->status != 200) code = mn_status_fail(r, *out, *got, "manifest");
    if (code != MODNET_OK) { free(*out); *out = NULL; *got = 0; }
    return code;
}

int modnet_get_unit_manifest(const char *hash, char **out, size_t *len, const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    char route[112], have[MODNET_HASH_HEX + 1];
    unsigned char *head = NULL, *body = NULL;
    size_t got = 0, bgot = 0;
    unsigned long long size, start;
    double t0;
    int code;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (out) *out = NULL;
    if (len) *len = 0;
    if (!modnet_valid_hash(hash) || !out || !len) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    /* Fast path: direct edge-cached GET /mods/unit/<hash>/manifest (1 request, gzip-eligible, 0 DO archive plan). */
    {
        mn_req mq;
        _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/unit/%s/manifest", hash);
        memset(&mq, 0, sizeof mq);
        mq.verb = L"GET";
        mq.route = route;
        mq.max_response = 64ull << 20;
        code = mn_exchange(&mq, &body, &bgot, io, r);
        if (code != MODNET_OK) { free(body); return mn_end(r, t0, code); }
        if (r->status == 200) {
            if (!bgot) { free(body); return mn_end(r, t0, mn_fail(r, MODNET_E_PROTOCOL, "empty unit manifest")); }
            sh_mb_sha256_hex(body, bgot, have);
            if (strcmp(have, hash)) { free(body); return mn_end(r, t0, mn_fail(r, MODNET_E_HASH, NULL)); }
            *out = (char *)body;
            *len = bgot;
            return mn_end(r, t0, MODNET_OK);
        }
        if (r->status == 404 || r->status == 405 || r->status == 501) {
            /* If the Worker's manifest route explicitly reported the unit missing ("That unit is not in the mod store."),
             * return 404 directly; otherwise (older store / test stub without /manifest route) fall back to 2-Range. */
            char *err = r->status == 404 ? mn_error_text(body, bgot) : NULL;
            int known_missing = err && strstr(err, "That unit is not in the mod store") != NULL;
            free(err);
            if (known_missing) {
                code = mn_status_fail(r, body, bgot, "manifest");
                free(body);
                return mn_end(r, t0, code);
            }
            free(body);
            body = NULL;
            bgot = 0;
        } else {
            code = mn_status_fail(r, body, bgot, "manifest");
            free(body);
            return mn_end(r, t0, code);
        }
    }
    _snprintf_s(route, sizeof route, _TRUNCATE, "/mods/unit/%s/archive", hash);
    /* Fallback: local header of the archive's first entry: 30 bytes and the name "unit.json"; its data follows, stored. */
    code = mn_archive_range(route, 0, 30 + 9, &head, &got, io, r);
    if (code != MODNET_OK) return mn_end(r, t0, code);
    if (got < 39 || mn_u32(head) != 0x04034b50ul || mn_u16(head + 8) != 0 || mn_u16(head + 26) != 9 ||
        memcmp(head + 30, "unit.json", 9) || mn_u32(head + 18) != mn_u32(head + 22) || !mn_u32(head + 18)) {
        free(head);
        return mn_end(r, t0, mn_fail(r, MODNET_E_PROTOCOL, "the unit's archive does not begin with its manifest"));
    }
    size = mn_u32(head + 18);
    start = 30ull + 9 + mn_u16(head + 28);
    free(head);
    if (size > (64ull << 20)) return mn_end(r, t0, mn_fail(r, MODNET_E_TOO_LARGE, "the unit's manifest is too large"));
    code = mn_archive_range(route, start, size, &body, &bgot, io, r);
    if (code != MODNET_OK) return mn_end(r, t0, code);
    if (bgot != size) { free(body); return mn_end(r, t0, mn_fail(r, MODNET_E_PROTOCOL, "the store sent a different byte range")); }
    sh_mb_sha256_hex(body, bgot, have);
    if (strcmp(have, hash)) { free(body); return mn_end(r, t0, mn_fail(r, MODNET_E_HASH, NULL)); }
    *out = (char *)body;
    *len = bgot;
    return mn_end(r, t0, MODNET_OK);
}

void modnet_unit_manifests_free(modnet_unit_manifest *items, size_t n)
{
    size_t i;
    if (!items) return;
    for (i = 0; i < n; i++) {
        free(items[i].bytes);
        items[i].bytes = NULL;
        items[i].len = 0;
        items[i].state = MODNET_UNIT_MISSING;
    }
}

int modnet_get_unit_manifests(const char *const *hashes, size_t n, modnet_unit_manifest *out,
                              const modnet_io *io, modnet_result *r)
{
    modnet_result local;
    double t0;
    size_t at = 0;
    int code = MODNET_OK;
    if (!r) r = &local;
    mn_begin(r, &t0);
    if (n && (!hashes || !out)) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, NULL));
    for (size_t i = 0; i < n; i++) {
        out[i].state = MODNET_UNIT_MISSING;
        out[i].bytes = NULL;
        out[i].len = 0;
        if (!modnet_valid_hash(hashes[i])) return mn_end(r, t0, mn_fail(r, MODNET_E_ARG, "bad unit hash"));
    }
    while (at < n && code == MODNET_OK) {
        size_t batch = n - at > MODNET_MANIFESTS_MAX ? MODNET_MANIFESTS_MAX : n - at, i;
        mn_buf body = {0};
        unsigned char *resp = NULL;
        size_t rlen = 0;
        mn_req q;
        mn_puts(&body, "{\"units\":[");
        for (i = 0; i < batch; i++) {
            if (i) mn_puts(&body, ",");
            mn_puts(&body, "\"");
            mn_put(&body, hashes[at + i], MODNET_HASH_HEX);
            mn_puts(&body, "\"");
        }
        mn_puts(&body, "]}");
        if (body.bad) { free(body.p); code = mn_fail(r, MODNET_E_NOMEM, NULL); break; }
        memset(&q, 0, sizeof q);
        q.verb = L"POST";
        q.route = "/mods/units/manifests";
        q.content_type = "application/json";
        q.body = (const unsigned char *)body.p;
        q.body_len = body.n;
        q.receive_ms = 60000;
        q.max_response = 64ull << 20;
        code = mn_exchange(&q, &resp, &rlen, io, r);
        free(body.p);
        if (code == MODNET_OK && (r->status == 404 || r->status == 405 || r->status == 501)) {
            code = mn_fail(r, MODNET_E_NOT_FOUND, "batch manifests route not available (HTTP %d)", r->status);
        } else if (code == MODNET_OK && r->status != 200) {
            code = mn_status_fail(r, resp, rlen, "manifests");
        } else if (code == MODNET_OK) {
            mpj *root = mpj_parse_decoded((const char *)resp, rlen, 0);
            const mpj *manifests = root && root->type == MPJ_OBJ ? mpj_get(root, "manifests") : NULL;
            if (!manifests || manifests->type != MPJ_OBJ)
                code = mn_fail(r, MODNET_E_PROTOCOL, "manifests: the answer has no manifests object");
            for (i = 0; code == MODNET_OK && i < batch; i++) {
                const mpj *entry = mpj_get(manifests, hashes[at + i]);
                const mpj *st = entry && entry->type == MPJ_OBJ ? mpj_get(entry, "state") : NULL;
                if (!st || st->type != MPJ_STR) {
                    code = mn_fail(r, MODNET_E_PROTOCOL, "manifests: the answer leaves out a unit");
                    break;
                }
                if (mpj_str_is(st, "held")) {
                    const mpj *m = mpj_get(entry, "manifest");
                    char have[MODNET_HASH_HEX + 1];
                    char *copy;
                    if (!m || m->type != MPJ_STR || !m->len) {
                        code = mn_fail(r, MODNET_E_PROTOCOL, "manifests: a held unit carries no manifest");
                        break;
                    }
                    sh_mb_sha256_hex(m->text, m->len, have);
                    if (strcmp(have, hashes[at + i])) {
                        code = mn_fail(r, MODNET_E_HASH, "manifests: a unit's manifest did not match its hash");
                        break;
                    }
                    copy = (char *)malloc(m->len + 1);
                    if (!copy) { code = mn_fail(r, MODNET_E_NOMEM, NULL); break; }
                    memcpy(copy, m->text, m->len);
                    copy[m->len] = 0;
                    out[at + i].state = MODNET_UNIT_HELD;
                    out[at + i].bytes = copy;
                    out[at + i].len = m->len;
                } else if (mpj_str_is(st, "removed")) {
                    out[at + i].state = MODNET_UNIT_REMOVED;
                } else if (mpj_str_is(st, "missing")) {
                    out[at + i].state = MODNET_UNIT_MISSING;
                } else {
                    code = mn_fail(r, MODNET_E_PROTOCOL, "manifests: unexpected unit state");
                    break;
                }
            }
            mpj_free(root);
        }
        free(resp);
        at += batch;
    }
    if (code != MODNET_OK && out) modnet_unit_manifests_free(out, n);
    return mn_end(r, t0, code);
}

/* ------------------------------------------------------------ the background lane ---- */

typedef struct mn_bg_job {
    struct mn_bg_job *next;
    struct mn_bg_job *active_next;   /* the running jobs, which a cancel stops */
    volatile long cancel;            /* this job's own flag: a job queued after a cancel never sees an earlier one */
    char name[64];
    modnet_job_fn run;
    modnet_job_done_fn done;
    void *context;
} mn_bg_job;

static SRWLOCK g_bg_lock = SRWLOCK_INIT;
static mn_bg_job *g_bg_queue, *g_bg_active;
static int g_bg_threads, g_bg_running;
static volatile long g_fg_wanted;
static volatile LONG g_bg_yields;
static HANDLE g_bg_idle;                     /* manual-reset, signalled while nothing is queued or running */

int modnet_on_bg_lane(void) { return t_mn_bg; }
unsigned modnet_bg_yields(void) { return (unsigned)InterlockedCompareExchange(&g_bg_yields, 0, 0); }

void modnet_foreground_want(int delta)
{
    if (InterlockedExchangeAdd(&g_fg_wanted, delta) + delta < 0) InterlockedExchange(&g_fg_wanted, 0);
}

static int mn_foreground_busy(void)
{
    return InterlockedCompareExchange(&g_fg_wanted, 0, 0) > 0 || modnet_job_busy(NULL, 0);
}

/* A background request waits here while the foreground has work: it yields between two transfers. */
static int mn_bg_gate(const modnet_io *io)
{
    int counted = 0;
    while (mn_foreground_busy()) {
        if (!counted) { InterlockedIncrement(&g_bg_yields); counted = 1; }
        if (mn_cancelled(io)) return MODNET_E_CANCELLED;
        Sleep(20);
    }
    /* a cancel that came while it waited holds even when the foreground finished in the same moment */
    return mn_cancelled(io) ? MODNET_E_CANCELLED : MODNET_OK;
}

int modnet_background_gate(const modnet_io *io) { return mn_bg_gate(io); }

static DWORD WINAPI mn_bg_thread(LPVOID unused)
{
    (void)unused;
    t_mn_bg = 1;
    for (;;) {
        mn_bg_job *job;
        modnet_io io;
        int result;
        AcquireSRWLockExclusive(&g_bg_lock);
        job = g_bg_queue;
        if (job) { g_bg_queue = job->next; g_bg_running++; job->active_next = g_bg_active; g_bg_active = job; }
        else {
            g_bg_threads--;
            if (!g_bg_threads) SetEvent(g_bg_idle);
            ReleaseSRWLockExclusive(&g_bg_lock);
            return 0;
        }
        ReleaseSRWLockExclusive(&g_bg_lock);
        memset(&io, 0, sizeof io);
        io.cancel = &job->cancel;
        result = InterlockedCompareExchange(&job->cancel, 0, 0) ? MODNET_E_CANCELLED : job->run(job->context, &io);
        AcquireSRWLockExclusive(&g_bg_lock);
        {
            mn_bg_job **a;
            for (a = &g_bg_active; *a; a = &(*a)->active_next) if (*a == job) { *a = job->active_next; break; }
        }
        ReleaseSRWLockExclusive(&g_bg_lock);
        if (job->done) job->done(job->context, result);
        free(job);
        AcquireSRWLockExclusive(&g_bg_lock);
        g_bg_running--;
        ReleaseSRWLockExclusive(&g_bg_lock);
    }
}

int modnet_bg_submit(const char *name, modnet_job_fn run, modnet_job_done_fn done, void *context)
{
    mn_bg_job *job, **link;
    HANDLE t = NULL;
    if (!run || !(job = (mn_bg_job *)calloc(1, sizeof *job))) return 0;
    strncpy_s(job->name, sizeof job->name, name ? name : "background", _TRUNCATE);
    job->run = run;
    job->done = done;
    job->context = context;
    AcquireSRWLockExclusive(&g_bg_lock);
    if (!g_bg_idle && !(g_bg_idle = CreateEventW(NULL, TRUE, TRUE, NULL))) {
        ReleaseSRWLockExclusive(&g_bg_lock);
        free(job);
        return 0;
    }
    {
        int pending = g_bg_running;
        for (link = &g_bg_queue; *link; link = &(*link)->next) pending++;
        *link = job;
        pending++;
        ResetEvent(g_bg_idle);
        /* one thread per job, up to the lane's limit; a thread takes the next queued job when it finishes one */
        if (g_bg_threads < MODNET_BG_LANES && g_bg_threads < pending) {
            t = CreateThread(NULL, 0, mn_bg_thread, NULL, 0, NULL);
            if (t) g_bg_threads++;
        }
    }
    if (!t && !g_bg_threads) {
        /* No lane thread could start and none runs: the job is not queued. */
        *link = NULL;
        SetEvent(g_bg_idle);
        ReleaseSRWLockExclusive(&g_bg_lock);
        free(job);
        return 0;
    }
    ReleaseSRWLockExclusive(&g_bg_lock);
    if (t) CloseHandle(t);
    return 1;
}

int modnet_bg_busy(void)
{
    int n = 0;
    mn_bg_job *j;
    AcquireSRWLockShared(&g_bg_lock);
    n = g_bg_running;
    for (j = g_bg_queue; j; j = j->next) n++;
    ReleaseSRWLockShared(&g_bg_lock);
    return n;
}

int modnet_bg_wait(unsigned timeout_ms)
{
    HANDLE ev;
    AcquireSRWLockShared(&g_bg_lock);
    ev = g_bg_idle;
    ReleaseSRWLockShared(&g_bg_lock);
    if (!ev) return 1;
    return WaitForSingleObject(ev, timeout_ms) == WAIT_OBJECT_0;
}

/* Stop the lane's work as it stands now: each running job is told to stop, and each queued job is answered cancelled
 * without running. A job submitted after this call runs. */
void modnet_bg_cancel(void)
{
    mn_bg_job *queued, *a, *next;
    AcquireSRWLockExclusive(&g_bg_lock);
    for (a = g_bg_active; a; a = a->active_next) InterlockedExchange(&a->cancel, 1);
    queued = g_bg_queue;
    g_bg_queue = NULL;   /* answered below; the running jobs keep the lane busy until they return */
    ReleaseSRWLockExclusive(&g_bg_lock);
    for (a = queued; a; a = next) {
        next = a->next;
        if (a->done) a->done(a->context, MODNET_E_CANCELLED);
        free(a);
    }
}
