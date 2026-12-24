/* mod_store_stub.h -- a minimal HTTP server on 127.0.0.1 for the tests of the store's client (modnet_test,
 * modcache_test).
 *
 * A Winsock HTTP/1.1 server on a thread, one request per connection (Connection: close). It answers every route with a
 * 404 JSON error, which is enough to observe the client's request rules: the last GET path, the request count, and one
 * injected failure (a status for the next request whose "METHOD path" starts with a prefix). A test that needs
 * answers sets `route` (any request, with its body; 1 when it answered) and `stream` (a blob or a unit's archive).
 *
 * Requires ws2_32.lib. */
#ifndef SNAPMAP_PLUS_MOD_STORE_STUB_H
#define SNAPMAP_PLUS_MOD_STORE_STUB_H

#include "heap_out.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")

typedef struct stub_state {
    SOCKET listener;
    HANDLE thread;
    int port;
    volatile LONG stop;
    volatile LONG active;
    CRITICAL_SECTION cs;
    int requests;
    size_t large_body;           /* opt into capturing full multipart PUTs */
    char last_method[8], last_path[200];
    char last_get[200];           /* the path of the last GET or HEAD */
    char fail_prefix[48];         /* the next request whose "METHOD path" starts with this ... */
    int fail_status;              /* ... gets this status and a JSON error */
    void (*stream)(SOCKET, const char *);
    int (*route)(SOCKET, const char *method, const char *path, const char *body, size_t body_len);
    const char *head;             /* while `route` runs: the request's head (request line and headers) */
} stub_state;

static stub_state g_stub;

static void stub_send_ex(SOCKET s, int status, const char *ctype, const void *body, size_t len, int head_only)
{
    char head[512];
    const char *reason = status == 200 ? "OK" : status == 404 ? "Not Found" : status == 429 ? "Too Many Requests"
                       : status == 451 ? "Unavailable For Legal Reasons" : status >= 500 ? "Service Unavailable" : "Error";
    int n = _snprintf_s(head, sizeof head, _TRUNCATE,
                        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                        status, reason, ctype, (unsigned)len);
    send(s, head, n, 0);
    if (!head_only && len) send(s, (const char *)body, (int)len, 0);
}

static void stub_json(SOCKET s, int status, const char *json)
{
    stub_send_ex(s, status, "application/json", json, strlen(json), 0);
}

static void stub_route(SOCKET s, const char *method, const char *path)
{
    char out[256], probe[48];
    _snprintf_s(probe, sizeof probe, _TRUNCATE, "%s %s", method, path);
    if (g_stub.fail_prefix[0] && strncmp(probe, g_stub.fail_prefix, strlen(g_stub.fail_prefix)) == 0) {
        int st = g_stub.fail_status;
        g_stub.fail_prefix[0] = 0;
        _snprintf_s(out, sizeof out, _TRUNCATE, "{\"error\":\"injected failure %d\"}", st);
        stub_send_ex(s, st, "application/json", out, strlen(out), !strcmp(method, "HEAD"));
        return;
    }
    stub_json(s, 404, "{\"error\":\"not found\"}");
}

static void stub_serve_one(SOCKET s)
{
    char *head = (char *)malloc(16384);
    size_t got = 0;
    char *end = NULL, method[8] = "", path[200] = "";
    if (!head) return;
    while (got < 16383) {
        int r = recv(s, head + got, (int)(16383 - got), 0);
        if (r <= 0) break;
        got += (size_t)r;
        head[got] = 0;
        if ((end = strstr(head, "\r\n\r\n")) != NULL) break;
    }
    if (!end) { free(head); return; }
    *end = 0;
    sscanf_s(head, "%7s %199s", method, (unsigned)sizeof method, path, (unsigned)sizeof path);
    {
        /* The body: what came with the head, then the rest of Content-Length (a status request is small). */
        const char *cl = head;
        size_t want = 0, have = got - (size_t)(end + 4 - head);
        char *body = end + 4;
        while ((cl = strchr(cl, '\n')) != NULL) {
            cl++;
            if (!_strnicmp(cl, "Content-Length:", 15)) { want = (size_t)strtoul(cl + 15, NULL, 10); break; }
        }
        if (want > 16383 - (size_t)(body - head)) {
            size_t offset = (size_t)(body - head);
            if (want > g_stub.large_body) want = 16383 - offset;
            else {
                char *more = (char *)realloc(head, offset + want + 1);
                if (!more) { free(head); return; }
                head = more;
                body = head + offset;
            }
        }
        while (have < want) {
            int r = recv(s, body + have, (int)(want - have), 0);
            if (r <= 0) break;
            have += (size_t)r;
        }
        body[have] = 0;
        if (g_stub.route) {
            int answered;
            EnterCriticalSection(&g_stub.cs);
            g_stub.requests++;
            strcpy_s(g_stub.last_method, sizeof g_stub.last_method, method);
            strncpy_s(g_stub.last_path, sizeof g_stub.last_path, path, _TRUNCATE);
            g_stub.head = head;
            answered = g_stub.route(s, method, path, body, have);
            g_stub.head = NULL;
            if (answered && (!strcmp(method, "GET") || !strcmp(method, "HEAD")))
                strncpy_s(g_stub.last_get, sizeof g_stub.last_get, path, _TRUNCATE);
            if (!answered) g_stub.requests--;
            LeaveCriticalSection(&g_stub.cs);
            if (answered) { free(head); return; }
        }
    }
    EnterCriticalSection(&g_stub.cs);
    g_stub.requests++;
    if (!strcmp(method, "GET") || !strcmp(method, "HEAD")) strncpy_s(g_stub.last_get, sizeof g_stub.last_get, path, _TRUNCATE);
    strcpy_s(g_stub.last_method, sizeof g_stub.last_method, method);
    strncpy_s(g_stub.last_path, sizeof g_stub.last_path, path, _TRUNCATE);
    if (g_stub.stream && (!strncmp(path, "/mods/blob/", 11) ||
        (!strncmp(path, "/mods/unit/", 11) && strstr(path, "/archive")))) g_stub.stream(s, head);
    else stub_route(s, method, path);
    LeaveCriticalSection(&g_stub.cs);
    free(head);
}

static DWORD WINAPI stub_conn_thread(LPVOID arg)
{
    SOCKET c = (SOCKET)(uintptr_t)arg;
    stub_serve_one(c);
    shutdown(c, SD_SEND);
    closesocket(c);
    InterlockedDecrement(&g_stub.active);
    return 0;
}

static DWORD WINAPI stub_thread(LPVOID unused)
{
    (void)unused;
    while (!InterlockedCompareExchange(&g_stub.stop, 0, 0)) {
        HANDLE h;
        SOCKET c = accept(g_stub.listener, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        InterlockedIncrement(&g_stub.active);
        h = CreateThread(NULL, 0, stub_conn_thread, (LPVOID)(uintptr_t)c, 0, NULL);
        if (h) CloseHandle(h);
        else stub_conn_thread((LPVOID)(uintptr_t)c);
    }
    return 0;
}

/* Start the stub on an ephemeral loopback port. Returns the port, or 0. */
static int stub_start(void)
{
    WSADATA wsa;
    struct sockaddr_in a;
    int len = sizeof a;
    memset(&g_stub, 0, sizeof g_stub);
    InitializeCriticalSection(&g_stub.cs);
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    g_stub.listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_stub.listener == INVALID_SOCKET) return 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(g_stub.listener, (struct sockaddr *)&a, sizeof a) != 0 || listen(g_stub.listener, 16) != 0 ||
        getsockname(g_stub.listener, (struct sockaddr *)&a, &len) != 0)
        return 0;
    g_stub.port = ntohs(a.sin_port);
    g_stub.thread = CreateThread(NULL, 0, stub_thread, NULL, 0, NULL);
    return g_stub.thread ? g_stub.port : 0;
}

static void stub_stop(void)
{
    int w;
    InterlockedExchange(&g_stub.stop, 1);
    closesocket(g_stub.listener);
    if (g_stub.thread) { WaitForSingleObject(g_stub.thread, 5000); CloseHandle(g_stub.thread); }
    for (w = 0; w < 500 && InterlockedCompareExchange(&g_stub.active, 0, 0) > 0; w++) Sleep(10);
    DeleteCriticalSection(&g_stub.cs);
    WSACleanup();
}

static void stub_url(char *out, size_t cap)
{
    _snprintf_s(out, cap, _TRUNCATE, "http://127.0.0.1:%d", g_stub.port);
}

static void stub_fail_next(const char *prefix, int status)
{
    EnterCriticalSection(&g_stub.cs);
    strncpy_s(g_stub.fail_prefix, sizeof g_stub.fail_prefix, prefix, _TRUNCATE);
    g_stub.fail_status = status;
    LeaveCriticalSection(&g_stub.cs);
}

#endif /* SNAPMAP_PLUS_MOD_STORE_STUB_H */
