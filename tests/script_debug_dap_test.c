/* script_debug_dap_test.c -- offline unit tests for src/backend/script/script_debug.c:
 *   1. Solo-dev security gate: sh_script_dev_locked() != 0 (multi-peer session or client realm)
 *      refuses pipe listen, attach, and breakpoint arming.
 *   2. Zero detached overhead (LUA_MASKCOUNT only when 0 breakpoints) + O(1) < 8192 line bitset
 *      fast-path skipping non-breakpoint lines with zero lua_getinfo calls.
 *   3. Real local named pipe \\.\pipe\snapmap-plus-dap.<pid> end-to-end DAP session against a
 *      live embedded script_runtime Lua 5.4.9 mod VM: breakpoint hit, >140 ms real wall pause
 *      (under a 90 ms active wall_ms cap) + 6000 ms simulated QPC pause (> 5000 ms retail cap),
 *      stackTrace, scopes, variables (locals, upvalues, nested table), sandboxed evaluate
 *      (expression result, read-only global guard, infinite-loop step budget guard), next step,
 *      conditional breakpoint, continue, watchdog survival proof, and hook mask restoration.
 *   4. Live 0x32 co-op wire telemetry (netWireStats) reporting per-peer backpressure queue bytes,
 *      unacked reliable bytes, 0x15 batch coalescing counts, and active replicated var counts. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script/script_runtime.h"
#include "script/script_debug.h"
#include "script/api/net/script_api_net.h"
#include "../src/third_party/lua/lua.h"

static int g_fail = 0;
#define CHECK(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        g_fail = 1; \
    } \
} while (0)

#define SALT_DBG "daptest1"

static char g_lua_src[16384];

static int dbg_src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (_stricmp(salt, SALT_DBG) != 0) return 0;
    fn(fnctx, "main.lua");
    return 1;
}

static int dbg_src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx;
    if (_stricmp(salt, SALT_DBG) != 0 || _stricmp(rel, "main.lua") != 0) return 0;
    *len = strlen(g_lua_src);
    *text = (char *)malloc(*len + 1);
    if (!*text) return -1;
    memcpy(*text, g_lua_src, *len + 1);
    return 1;
}

static void dbg_src_release(void *ctx, char *text)
{
    (void)ctx;
    free(text);
}

static const sh_script_source k_dbg_source = { NULL, dbg_src_list, dbg_src_read, dbg_src_release };

/* ---- DAP pipe framing helpers for the test client thread ---- */

static int client_write_all(HANDLE h, const char *buf, DWORD len)
{
    DWORD off = 0;
    while (off < len) {
        DWORD w = 0;
        if (!WriteFile(h, buf + off, len - off, &w, NULL) || w == 0) return 0;
        off += w;
    }
    return 1;
}

static int client_send_dap(HANDLE h, const char *json)
{
    char hdr[64];
    size_t n = strlen(json);
    int hn = _snprintf_s(hdr, sizeof hdr, _TRUNCATE, "Content-Length: %zu\r\n\r\n", n);
    if (hn <= 0) return 0;
    return client_write_all(h, hdr, (DWORD)hn) && client_write_all(h, json, (DWORD)n);
}

typedef struct pipe_reader {
    char   buf[65536];
    size_t len;
} pipe_reader;

static char *client_recv_dap(HANDLE h, pipe_reader *r)
{
    for (;;) {
        char *hdr_end = NULL;
        size_t i;
        if (r->len >= 18) {
            for (i = 0; i + 3 < r->len; i++) {
                if (r->buf[i] == '\r' && r->buf[i + 1] == '\n' &&
                    r->buf[i + 2] == '\r' && r->buf[i + 3] == '\n') {
                    hdr_end = r->buf + i;
                    break;
                }
            }
        }
        if (hdr_end) {
            size_t hdr_bytes = (size_t)(hdr_end - r->buf) + 4;
            const char *cl;
            size_t body_len;
            *hdr_end = 0;
            cl = strstr(r->buf, "Content-Length:");
            if (!cl) return NULL;
            body_len = (size_t)strtoul(cl + 15, NULL, 10);
            *hdr_end = '\r';
            if (body_len == 0 || hdr_bytes + body_len > sizeof r->buf) return NULL;
            if (r->len >= hdr_bytes + body_len) {
                char *out = (char *)malloc(body_len + 1);
                if (!out) return NULL;
                memcpy(out, r->buf + hdr_bytes, body_len);
                out[body_len] = 0;
                memmove(r->buf, r->buf + hdr_bytes + body_len, r->len - (hdr_bytes + body_len));
                r->len -= (hdr_bytes + body_len);
                return out;
            }
        }
        if (r->len + 2048 > sizeof r->buf) return NULL;
        {
            DWORD got = 0;
            if (!ReadFile(h, r->buf + r->len, 2048, &got, NULL) || got == 0)
                return NULL;
            r->len += (size_t)got;
        }
    }
}

/* Receive frames until one contains `needle` (freeing intermediate events like "initialized"). */
static char *client_recv_matching(HANDLE h, pipe_reader *r, const char *needle)
{
    int guard;
    for (guard = 0; guard < 16; guard++) {
        char *msg = client_recv_dap(h, r);
        if (!msg) return NULL;
        if (strstr(msg, needle) != NULL) return msg;
        free(msg);
    }
    return NULL;
}

static int extract_int_after(const char *json, const char *key)
{
    const char *p = json ? strstr(json, key) : NULL;
    if (!p) return 0;
    p += strlen(key);
    while (*p == ' ' || *p == ':' || *p == '"') p++;
    return atoi(p);
}

typedef struct dap_client_result {
    HANDLE ready_ev;
    int    connected;
    int    init_ok;
    int    bp_set_ok;
    int    hit_bp_event;
    int    stack_ok;
    int    locals_ok;
    int    table_child_ok;
    int    upvalues_ok;
    int    eval_math_ok;
    int    eval_readonly_ok;
    int    eval_inf_loop_ok;
    int    step_next_ok;
    int    cond_bp_ok;
    int    wire_stats_ok;
    int    disconnect_ok;
} dap_client_result;

static DWORD WINAPI dap_client_thread(LPVOID param)
{
    dap_client_result *res = (dap_client_result *)param;
    wchar_t pipe_name[96];
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    pipe_reader rd;
    char *msg;
    int attempt;
    int locals_ref = 0, upvals_ref = 0, table_ref = 0;
    char req[512];

    memset(&rd, 0, sizeof rd);
    if (!sh_script_debug_pipe_name(pipe_name, sizeof(pipe_name) / sizeof(pipe_name[0]))) {
        SetEvent(res->ready_ev);
        return 0;
    }

    for (attempt = 0; attempt < 40; attempt++) {
        hPipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (hPipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(pipe_name, 100);
        else Sleep(10);
    }
    if (hPipe == INVALID_HANDLE_VALUE) {
        SetEvent(res->ready_ev);
        return 0;
    }
    res->connected = 1;

    /* 1. initialize + attach + setBreakpoints (line 9 unconditional, line 16 conditional i == 3) */
    client_send_dap(hPipe, "{\"seq\":1,\"type\":\"request\",\"command\":\"initialize\",\"arguments\":{}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"initialize\"");
    if (msg && strstr(msg, "\"success\":true") && strstr(msg, "\"supportsConditionalBreakpoints\":true"))
        res->init_ok = 1;
    free(msg);

    client_send_dap(hPipe, "{\"seq\":2,\"type\":\"request\",\"command\":\"attach\",\"arguments\":{}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"attach\"");
    free(msg);

    client_send_dap(hPipe,
        "{\"seq\":3,\"type\":\"request\",\"command\":\"setBreakpoints\",\"arguments\":{"
        "\"source\":{\"path\":\"C:/mods/test_mod/scripts/main.lua\"},"
        "\"breakpoints\":[{\"line\":9},{\"line\":16,\"condition\":\"i == 3\"}]"
        "}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"setBreakpoints\"");
    if (msg && strstr(msg, "\"verified\":true") && strstr(msg, "\"line\":9") && strstr(msg, "\"line\":16"))
        res->bp_set_ok = 1;
    free(msg);

    client_send_dap(hPipe, "{\"seq\":4,\"type\":\"request\",\"command\":\"configurationDone\",\"arguments\":{}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"configurationDone\"");
    free(msg);

    /* Signal the main thread that breakpoints are armed on the live pipe! */
    SetEvent(res->ready_ev);

    /* 2. Wait for the Lua VM to hit line 9 inside compute_phase(175). */
    msg = client_recv_matching(hPipe, &rd, "\"event\":\"stopped\"");
    if (msg && strstr(msg, "\"reason\":\"breakpoint\""))
        res->hit_bp_event = 1;
    free(msg);

    /* Hold paused for > 140 ms real wall time (exceeding the active 90 ms wall_ms test limit!)
     * AND inject 6000 ms of simulated pause QPC ticks (> 5000 ms retail SH_SCRIPT_WALL_MS!). */
    sh_script_debug_test_simulate_pause_ms(6000);
    Sleep(145);

    /* 3. Inspect stackTrace, scopes, Locals (including nested table), Upvalues, and evaluate. */
    client_send_dap(hPipe, "{\"seq\":5,\"type\":\"request\",\"command\":\"stackTrace\",\"arguments\":{\"threadId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"stackTrace\"");
    if (msg && strstr(msg, "compute_phase") && strstr(msg, "main.lua") && strstr(msg, "\"line\":9"))
        res->stack_ok = 1;
    free(msg);

    client_send_dap(hPipe, "{\"seq\":6,\"type\":\"request\",\"command\":\"scopes\",\"arguments\":{\"frameId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"scopes\"");
    if (msg) {
        const char *loc = strstr(msg, "\"name\":\"Locals\"");
        const char *upv = strstr(msg, "\"name\":\"Upvalues\"");
        if (loc) locals_ref = extract_int_after(loc, "\"variablesReference\"");
        if (upv) upvals_ref = extract_int_after(upv, "\"variablesReference\"");
    }
    free(msg);

    if (locals_ref > 0) {
        _snprintf_s(req, sizeof req, _TRUNCATE,
            "{\"seq\":7,\"type\":\"request\",\"command\":\"variables\",\"arguments\":{\"variablesReference\":%d}}",
            locals_ref);
        client_send_dap(hPipe, req);
        msg = client_recv_matching(hPipe, &rd, "\"command\":\"variables\"");
        if (msg && strstr(msg, "\"name\":\"hp\",\"value\":\"175\"") && strstr(msg, "\"name\":\"phase\"")) {
            const char *ld = strstr(msg, "\"name\":\"loadout\"");
            res->locals_ok = 1;
            if (ld) table_ref = extract_int_after(ld, "\"variablesReference\"");
        }
        free(msg);
    }

    if (table_ref > 0) {
        _snprintf_s(req, sizeof req, _TRUNCATE,
            "{\"seq\":8,\"type\":\"request\",\"command\":\"variables\",\"arguments\":{\"variablesReference\":%d}}",
            table_ref);
        client_send_dap(hPipe, req);
        msg = client_recv_matching(hPipe, &rd, "\"command\":\"variables\"");
        if (msg && strstr(msg, "\"name\":\"armor\",\"value\":\"120\""))
            res->table_child_ok = 1;
        free(msg);
    }

    if (upvals_ref > 0) {
        _snprintf_s(req, sizeof req, _TRUNCATE,
            "{\"seq\":9,\"type\":\"request\",\"command\":\"variables\",\"arguments\":{\"variablesReference\":%d}}",
            upvals_ref);
        client_send_dap(hPipe, req);
        msg = client_recv_matching(hPipe, &rd, "\"command\":\"variables\"");
        if (msg && strstr(msg, "\"name\":\"boss_tag\"") && strstr(msg, "cyber"))
            res->upvalues_ok = 1;
        free(msg);
    }

    /* Watch evaluation: local math, read-only global guard, and runaway loop guard. */
    client_send_dap(hPipe,
        "{\"seq\":10,\"type\":\"request\",\"command\":\"evaluate\","
        "\"arguments\":{\"expression\":\"hp + loadout.armor\",\"frameId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"evaluate\"");
    if (msg && strstr(msg, "\"success\":true") && strstr(msg, "\"result\":\"295\""))
        res->eval_math_ok = 1;
    free(msg);

    client_send_dap(hPipe,
        "{\"seq\":11,\"type\":\"request\",\"command\":\"evaluate\","
        "\"arguments\":{\"expression\":\"tampered_global = 99\",\"frameId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"evaluate\"");
    if (msg && strstr(msg, "\"success\":false") && strstr(msg, "read-only"))
        res->eval_readonly_ok = 1;
    free(msg);

    client_send_dap(hPipe,
        "{\"seq\":12,\"type\":\"request\",\"command\":\"evaluate\","
        "\"arguments\":{\"expression\":\"while true do end\",\"frameId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"evaluate\"");
    if (msg && strstr(msg, "\"success\":false") && strstr(msg, "budget"))
        res->eval_inf_loop_ok = 1;
    free(msg);

    /* Query live 0x32 wire stats over the DAP pipe while paused. */
    client_send_dap(hPipe, "{\"seq\":13,\"type\":\"request\",\"command\":\"netWireStats\",\"arguments\":{}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"netWireStats\"");
    if (msg && strstr(msg, "\"wireByte\":\"0x32\"") && strstr(msg, "\"txQueueCapBytes\":16384") &&
        strstr(msg, "\"unackedDropCliffBytes\":8000"))
        res->wire_stats_ok = 1;
    free(msg);

    /* 4. Single-step ('next') to line 10, verify stopped(step). */
    client_send_dap(hPipe, "{\"seq\":14,\"type\":\"request\",\"command\":\"next\",\"arguments\":{\"threadId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"next\"");
    free(msg);

    msg = client_recv_matching(hPipe, &rd, "\"event\":\"stopped\"");
    if (msg && strstr(msg, "\"reason\":\"step\""))
        res->step_next_ok = 1;
    free(msg);

    /* 5. Continue -> must skip i==1 and i==2 and stop on conditional breakpoint line 16 at i==3! */
    client_send_dap(hPipe, "{\"seq\":15,\"type\":\"request\",\"command\":\"continue\",\"arguments\":{\"threadId\":1}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"continue\"");
    free(msg);

    msg = client_recv_matching(hPipe, &rd, "\"event\":\"stopped\"");
    if (msg && strstr(msg, "\"reason\":\"breakpoint\"")) {
        free(msg);
        client_send_dap(hPipe,
            "{\"seq\":16,\"type\":\"request\",\"command\":\"evaluate\","
            "\"arguments\":{\"expression\":\"i\",\"frameId\":1}}");
        msg = client_recv_matching(hPipe, &rd, "\"command\":\"evaluate\"");
        if (msg && strstr(msg, "\"result\":\"3\""))
            res->cond_bp_ok = 1;
    }
    free(msg);

    /* 6. Disconnect: clears breakpoints and resumes the VM cleanly. */
    client_send_dap(hPipe, "{\"seq\":17,\"type\":\"request\",\"command\":\"disconnect\",\"arguments\":{}}");
    msg = client_recv_matching(hPipe, &rd, "\"command\":\"disconnect\"");
    if (msg && strstr(msg, "\"success\":true"))
        res->disconnect_ok = 1;
    free(msg);

    CloseHandle(hPipe);
    return 0;
}

/* ---- fake multi-peer / co-op 0x32 wire harness ---- */

static int g_fake_peers = 1;
static int g_peer1_unacked = 3980; /* forces local backpressure queue, then drains in a coalesced 0x15 batch */
static int g_sent_custom_pkts = 0;

static int fake_remote_peers(void) { return g_fake_peers > 1 ? g_fake_peers - 1 : 0; }
static int fake_is_host(void) { return 1; }
static int fake_is_mp(void) { return g_fake_peers > 1; }
static int fake_peer_count(void) { return g_fake_peers; }
static int fake_local_peer(void) { return -1; }
static int fake_host_peer(void) { return -1; }
static int fake_peer_unacked(int peer)
{
    if (peer == 1 && g_fake_peers > 1) return g_peer1_unacked;
    return -1;
}
static int fake_send_custom(const uint8_t *pkt, size_t len, int to_host, uint16_t mask)
{
    (void)pkt; (void)len; (void)to_host; (void)mask;
    g_sent_custom_pkts++;
    return 1;
}

static void test_security_gate(void)
{
    sh_dap_bp_spec bp = { 5, NULL };
    char *resp = NULL;

    /* Lock via remote co-op peer presence. */
    g_fake_peers = 2;
    sh_script_set_remote_peers(fake_remote_peers);
    CHECK(sh_script_dev_locked() == 1);
    CHECK(sh_script_debug_listen(1) == 0);
    CHECK(sh_script_debug_set_breakpoints("scripts\\main.lua", &bp, 1) == -1);
    resp = sh_script_debug_handle_dap_json(
        "{\"seq\":1,\"type\":\"request\",\"command\":\"attach\",\"arguments\":{}}", 63, NULL);
    CHECK(resp != NULL && strstr(resp, "\"success\":false") != NULL);
    free(resp);

    /* Lock via client presentation realm even with 0 remote peers. */
    g_fake_peers = 1;
    sh_script_set_remote_peers(NULL);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(sh_script_dev_locked() == 1);
    CHECK(sh_script_debug_listen(1) == 0);
    CHECK(sh_script_debug_set_breakpoints("scripts\\main.lua", &bp, 1) == -1);

    /* Restore solo host mode. */
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(sh_script_dev_locked() == 0);
}

static void test_live_pipe_dap_and_watchdog(void)
{
    sh_script_mod_desc mod;
    sh_script_limits tight;
    sh_dap_bp_spec high_bp = { 500, NULL };
    unsigned long fast_skips = 0, getinfo_calls = 0;
    long long comp_ticks = 0;
    sh_script_mod_info info;
    dap_client_result cres;
    HANDLE hClient;

    /* Line numbers in g_lua_src are exact for breakpoint tests:
     * 1: api = 1
     * 2: local boss_tag = "cyber"
     * 3: completed_ticks = 0
     * 4: cond_sum = 0
     * 5: local function compute_phase(hp)
     * 6:     local phase = "enraged"
     * 7:     local loadout = { armor = 120 }
     * 8:     local bonus = 25
     * 9:     return hp + bonus + loadout.armor
     * 10: end
     * 11: every(0, function()
     * 12:     local total = compute_phase(175)
     * 13:     local s = 0
     * 14:     for i = 1, 5 do
     * 15:         s = s + i
     * 16:         cond_sum = s + total
     * 17:     end
     * 18:     completed_ticks = completed_ticks + 1
     * 19: end)
     */
    strcpy_s(g_lua_src, sizeof g_lua_src,
        "api = 1\n"
        "local boss_tag = \"cyber\"\n"
        "completed_ticks = 0\n"
        "cond_sum = 0\n"
        "local function compute_phase(hp)\n"
        "    local phase = boss_tag .. \"_enraged\"\n"
        "    local loadout = { armor = 120 }\n"
        "    local bonus = 25\n"
        "    return hp + bonus + loadout.armor\n"
        "end\n"
        "every(0, function()\n"
        "    local total = compute_phase(175)\n"
        "    local s = 0\n"
        "    for i = 1, 5 do\n"
        "        s = s + i\n"
        "        cond_sum = s + total\n"
        "    end\n"
        "    completed_ticks = completed_ticks + 1\n"
        "end)\n");

    sh_script_debug_shutdown();
    sh_script_debug_init();

    /* Tight 90 ms wall-clock watchdog so an uncompensated 145 ms pause would trip SH_SCRIPT_STOP_WALL! */
    tight.wall_ms = 90;
    tight.mem_bytes = SH_SCRIPT_MEM_LIMIT;
    sh_script_limits_set(&tight);

    mod.salt = SALT_DBG;
    mod.name = "DAP Debug Mod";
    CHECK(sh_script_map_start(&mod, 1, &k_dbg_source, 42, 1.0) == 1);
    CHECK(sh_script_status(SALT_DBG) == SH_SCRIPT_RUNNING);

    /* A. Zero detached overhead: with 0 breakpoints, VM has pure LUA_MASKCOUNT only. */
    CHECK(sh_script_debug_mod_hook_mask(SALT_DBG) == LUA_MASKCOUNT);

    /* B. O(1) < 8192 line bitset fast-path: arm line 500 (never hit), run a tick, verify 0 lua_getinfo calls. */
    CHECK(sh_script_debug_set_breakpoints("scripts\\main.lua", &high_bp, 1) == 1);
    sh_script_tick(1.016, 0.016);
    CHECK(sh_script_debug_mod_hook_mask(SALT_DBG) == (LUA_MASKCOUNT | LUA_MASKLINE));
    sh_script_debug_get_stats(&fast_skips, &getinfo_calls, NULL);
    CHECK(fast_skips >= 15);
    CHECK(getinfo_calls == 0);
    sh_script_debug_clear_all_breakpoints();
    sh_script_tick(1.032, 0.016);
    CHECK(sh_script_debug_mod_hook_mask(SALT_DBG) == LUA_MASKCOUNT);

    /* C. Real Named Pipe DAP session with >140 ms real sleep + 6000 ms simulated pause. */
    CHECK(sh_script_debug_listen(1) == 1);
    CHECK(sh_script_debug_is_listening() == 1);

    memset(&cres, 0, sizeof cres);
    cres.ready_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(cres.ready_ev != NULL);
    hClient = CreateThread(NULL, 0, dap_client_thread, &cres, 0, NULL);
    CHECK(hClient != NULL);

    CHECK(WaitForSingleObject(cres.ready_ev, 5000) == WAIT_OBJECT_0);
    CHECK(cres.connected == 1);
    CHECK(cres.init_ok == 1);
    CHECK(cres.bp_set_ok == 1);

    /* Drive the tick that hits line 9, steps via 'next', hits conditional line 16 (i == 3), and resumes. */
    sh_script_tick(1.048, 0.016);

    CHECK(WaitForSingleObject(hClient, 8000) == WAIT_OBJECT_0);
    CloseHandle(hClient);
    CloseHandle(cres.ready_ev);

    CHECK(cres.hit_bp_event == 1);
    CHECK(cres.stack_ok == 1);
    CHECK(cres.locals_ok == 1);
    CHECK(cres.table_child_ok == 1);
    CHECK(cres.upvalues_ok == 1);
    CHECK(cres.eval_math_ok == 1);
    CHECK(cres.eval_readonly_ok == 1);
    CHECK(cres.eval_inf_loop_ok == 1);
    CHECK(cres.wire_stats_ok == 1);
    CHECK(cres.step_next_ok == 1);
    CHECK(cres.cond_bp_ok == 1);
    CHECK(cres.disconnect_ok == 1);

    /* Prove the 90 ms / 5000 ms watchdog did NOT stop the mod thanks to m->wall_start compensation! */
    CHECK(sh_script_status(SALT_DBG) == SH_SCRIPT_RUNNING);
    sh_script_debug_get_stats(NULL, NULL, &comp_ticks);
    CHECK(comp_ticks > 0);

    /* Run one post-disconnect tick: hook mask must be back to pure LUA_MASKCOUNT, and frame_ms clean. */
    sh_script_tick(1.064, 0.016);
    CHECK(sh_script_debug_mod_hook_mask(SALT_DBG) == LUA_MASKCOUNT);
    {
        int got_info = sh_script_mod_info_get(SALT_DBG, &info);
        CHECK(got_info == 1);
        if (got_info) {
            CHECK(info.status == SH_SCRIPT_RUNNING);
            CHECK(info.frame_ms >= 0.0 && info.frame_ms < 80.0);
            sh_script_mod_info_free(&info);
        }
    }

    sh_script_map_end();
    sh_script_limits_reset();
    CHECK(sh_script_debug_listen(0) == 1);
    CHECK(sh_script_debug_is_listening() == 0);
}

static char g_con_buf[4096];
static void grab_con_line(void *ctx, const char *line)
{
    (void)ctx;
    strcat_s(g_con_buf, sizeof g_con_buf, line);
    strcat_s(g_con_buf, sizeof g_con_buf, "\n");
}

static void test_net_wire_telemetry(void)
{
    sh_script_net_engine eng;
    sh_script_mod_desc mod;
    const char *wire_arg = "wire";
    char *json = NULL;

    sh_script_net_reset();
    sh_script_net_register();

    memset(&eng, 0, sizeof eng);
    eng.is_host       = fake_is_host;
    eng.is_multiplayer = fake_is_mp;
    eng.peer_count    = fake_peer_count;
    eng.local_peer    = fake_local_peer;
    eng.host_peer     = fake_host_peer;
    eng.peer_unacked  = fake_peer_unacked;
    eng.send_custom   = fake_send_custom;
    eng.batch_custom  = 1;

    g_fake_peers = 2;
    g_peer1_unacked = 3980;
    g_sent_custom_pkts = 0;
    sh_script_net_set_engine(&eng);

    strcpy_s(g_lua_src, sizeof g_lua_src,
        "api = 1\n"
        "net.set_var(\"wave\", 4)\n"
        "net.set_var(\"objective\", \"reactor_core\")\n"
        "net.send(\"remote\", \"hud_ping\", { x = 10, y = 20 })\n"
        "net.send(\"remote\", \"hud_ping\", { x = 30, y = 40 })\n");

    mod.salt = SALT_DBG;
    mod.name = "Wire Stats Mod";
    CHECK(sh_script_map_start(&mod, 1, &k_dbg_source, 7, 2.0) == 1);
    sh_script_tick(2.016, 0.016);
    CHECK(sh_script_status(SALT_DBG) == SH_SCRIPT_RUNNING);

    /* Before peer 1 acks, frames are held in peer 1's local 0x32 backpressure queue. */
    json = sh_script_debug_net_wire_stats_json();
    CHECK(json != NULL);
    if (json) {
        CHECK(strstr(json, "\"wireByte\":\"0x32\"") != NULL);
        CHECK(strstr(json, "\"txQueueCapBytes\":16384") != NULL);
        CHECK(strstr(json, "\"unackedDropCliffBytes\":8000") != NULL);
        CHECK(strstr(json, "\"maxGlobalVars\":512,\"activeGlobalVars\":2") != NULL);
        CHECK(strstr(json, "\"maxEntityVars\":1024") != NULL);
        CHECK(strstr(json, "\"peer\":1,\"connected\":true") != NULL);
        CHECK(extract_int_after(strstr(json, "\"peer\":1"), "\"txQueueBytes\"") > 0);
        CHECK(extract_int_after(strstr(json, "\"peer\":1"), "\"unackedBytes\"") == 3980);
    }
    free(json);

    /* Peer 1 acks down to 100 bytes -> sh_script_net_drain coalesces queued 0x32 frames into a 0x15 batch! */
    g_peer1_unacked = 100;
    sh_script_net_drain();
    json = sh_script_debug_net_wire_stats_json();
    CHECK(json != NULL);
    if (json) {
        CHECK(extract_int_after(json, "\"batchPackets\"") >= 1);
        CHECK(extract_int_after(json, "\"batchCoalescedFrames\"") >= 2);
        CHECK(extract_int_after(strstr(json, "\"peer\":1"), "\"txQueueBytes\"") == 0);
    }
    free(json);

    g_con_buf[0] = 0;
    sh_script_debug_console(1, &wire_arg, grab_con_line, NULL);
    CHECK(strstr(g_con_buf, "0x32 co-op wire stats:") != NULL);

    sh_script_map_end();
    g_fake_peers = 1;
    sh_script_net_set_engine(NULL);
    sh_script_net_reset();
    sh_script_debug_shutdown();
}

int main(void)
{
    test_security_gate();
    test_live_pipe_dap_and_watchdog();
    test_net_wire_telemetry();
    if (!g_fail) printf("PASS script_debug_dap_test\n");
    return g_fail ? 1 : 0;
}
