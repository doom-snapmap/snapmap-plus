/* script_debug.c -- see script_debug.h. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script_debug.h"
#include "script_internal.h"
#include "api/net/script_api_net.h"
#include "../../third_party/lua/lua.h"
#include "../../third_party/lua/lauxlib.h"

#define DAP_MAX_FILES         32
#define DAP_MAX_BPS_PER_FILE  64
#define DAP_PATH_CAP          260
#define DAP_COND_CAP          256
#define DAP_MAX_MOD_SLOTS     32
#define DAP_MAX_VAR_REFS      256
#define DAP_MAX_FRAME_BYTES   (256u * 1024u)
#define DAP_EVAL_STRIDE       2000
#define DAP_EVAL_MAX_HITS     25
#define DAP_REG_TABLES        "snapmap-plus.dap.tables"

typedef struct dap_bp {
    int      id;
    int      line;
    char     condition[DAP_COND_CAP];
    unsigned hits;
} dap_bp;

typedef struct dap_bp_file {
    int    used;
    char   path[DAP_PATH_CAP];
    char   norm[DAP_PATH_CAP];
    int    count;
    dap_bp bps[DAP_MAX_BPS_PER_FILE];
} dap_bp_file;

typedef struct dap_mod_slot {
    shs_mod *mod;
    LONG     synced_gen;
    int      armed;
    int      bp_count;
    int      has_high_line;
    uint64_t line_bits[SH_DAP_BITSET_WORDS];
} dap_mod_slot;

enum {
    VAR_REF_NONE     = 0,
    VAR_REF_LOCALS   = 1,
    VAR_REF_UPVALUES = 2,
    VAR_REF_TABLE    = 3
};

typedef struct dap_var_ref {
    int kind;
    int frame_level;
    int table_idx; /* index inside registry[DAP_REG_TABLES] */
} dap_var_ref;

/* ---- growable ASCII/UTF-8 JSON buffer ---- */

typedef struct dbg_buf {
    char  *data;
    size_t len;
    size_t cap;
    int    oom;
} dbg_buf;

static void db_init(dbg_buf *b)
{
    memset(b, 0, sizeof *b);
}

static void db_free(dbg_buf *b)
{
    free(b->data);
    memset(b, 0, sizeof *b);
}

static int db_reserve(dbg_buf *b, size_t extra)
{
    size_t need, ncap;
    char *p;
    if (b->oom) return 0;
    need = b->len + extra + 1;
    if (need <= b->cap) return 1;
    ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < need) ncap *= 2;
    p = (char *)realloc(b->data, ncap);
    if (!p) { b->oom = 1; return 0; }
    b->data = p;
    b->cap = ncap;
    return 1;
}

static void db_putc(dbg_buf *b, char c)
{
    if (!db_reserve(b, 1)) return;
    b->data[b->len++] = c;
    b->data[b->len] = 0;
}

static void db_putn(dbg_buf *b, const char *s, size_t n)
{
    if (!s || !n || !db_reserve(b, n)) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void db_puts(dbg_buf *b, const char *s)
{
    if (s) db_putn(b, s, strlen(s));
}

static void db_putf(dbg_buf *b, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (b->oom) return;
    va_start(ap, fmt);
    n = _vscprintf(fmt, ap);
    va_end(ap);
    if (n <= 0 || !db_reserve(b, (size_t)n)) return;
    va_start(ap, fmt);
    _vsnprintf_s(b->data + b->len, (size_t)n + 1, _TRUNCATE, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

static void db_json_str_n(dbg_buf *b, const char *s, size_t n)
{
    size_t i;
    db_putc(b, '"');
    for (i = 0; s && i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  db_puts(b, "\\\""); break;
        case '\\': db_puts(b, "\\\\"); break;
        case '\b': db_puts(b, "\\b");  break;
        case '\f': db_puts(b, "\\f");  break;
        case '\n': db_puts(b, "\\n");  break;
        case '\r': db_puts(b, "\\r");  break;
        case '\t': db_puts(b, "\\t");  break;
        default:
            if (c < 0x20 || c >= 0x7F) db_putf(b, "\\u%04x", (unsigned)c);
            else db_putc(b, (char)c);
            break;
        }
    }
    db_putc(b, '"');
}

static void db_json_str(dbg_buf *b, const char *s)
{
    db_json_str_n(b, s ? s : "", s ? strlen(s) : 0);
}

static char *db_take(dbg_buf *b)
{
    char *r;
    if (b->oom) { db_free(b); return NULL; }
    if (!b->data) return _strdup("");
    r = b->data;
    memset(b, 0, sizeof *b);
    return r;
}

/* ---- minimal structural JSON scanner for DAP requests ---- */

static const char *js_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *js_skip_string(const char *p, const char *end)
{
    if (p >= end || *p != '"') return end;
    p++;
    while (p < end) {
        if (*p == '\\') {
            p += (p + 1 < end) ? 2 : 1;
            continue;
        }
        if (*p == '"') return p + 1;
        p++;
    }
    return end;
}

static const char *js_skip_value(const char *p, const char *end)
{
    p = js_ws(p, end);
    if (p >= end) return end;
    if (*p == '"') return js_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (p < end && depth > 0) {
            if (*p == '"') { p = js_skip_string(p, end); continue; }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
        p++;
    return p;
}

static int js_unescape(const char *q_start, const char *q_end, char *out, size_t cap)
{
    const char *p = q_start;
    size_t w = 0;
    if (!out || !cap) return 0;
    out[0] = 0;
    if (p >= q_end || *p != '"') return 0;
    p++;
    while (p < q_end && *p != '"') {
        char c = *p++;
        if (c == '\\' && p < q_end) {
            char e = *p++;
            switch (e) {
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            case 'b':  c = '\b'; break;
            case 'f':  c = '\f'; break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            case 'u':
                if (p + 4 <= q_end) {
                    unsigned v = 0;
                    int k;
                    for (k = 0; k < 4; k++) {
                        char h = p[k];
                        v <<= 4;
                        if (h >= '0' && h <= '9') v |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') v |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') v |= (unsigned)(h - 'A' + 10);
                    }
                    p += 4;
                    c = (v > 0 && v < 0x80) ? (char)v : '?';
                }
                break;
            default: c = e; break;
            }
        }
        if (w + 1 < cap) out[w++] = c;
    }
    out[w] = 0;
    return 1;
}

/* Locate direct child key `want` inside JSON object [obj_start, obj_end). */
static int js_find_field(const char *obj_start, const char *obj_end, const char *want,
                         const char **val_start, const char **val_end)
{
    const char *p = js_ws(obj_start, obj_end);
    if (p >= obj_end || *p != '{') return 0;
    p++;
    for (;;) {
        const char *ks, *ke, *vs, *ve;
        char key[96];
        p = js_ws(p, obj_end);
        if (p >= obj_end || *p == '}') return 0;
        if (*p == ',') { p++; continue; }
        if (*p != '"') return 0;
        ks = p;
        ke = js_skip_string(p, obj_end);
        js_unescape(ks, ke, key, sizeof key);
        p = js_ws(ke, obj_end);
        if (p >= obj_end || *p != ':') return 0;
        p = js_ws(p + 1, obj_end);
        vs = p;
        ve = js_skip_value(p, obj_end);
        if (!strcmp(key, want)) {
            if (val_start) *val_start = vs;
            if (val_end)   *val_end = ve;
            return 1;
        }
        p = ve;
    }
}

static int js_get_str(const char *obj_s, const char *obj_e, const char *key, char *out, size_t cap)
{
    const char *vs, *ve;
    if (out && cap) out[0] = 0;
    if (!js_find_field(obj_s, obj_e, key, &vs, &ve)) return 0;
    return js_unescape(vs, ve, out, cap);
}

static int js_get_int(const char *obj_s, const char *obj_e, const char *key, int def_val)
{
    const char *vs, *ve;
    char tmp[32];
    size_t n;
    if (!js_find_field(obj_s, obj_e, key, &vs, &ve)) return def_val;
    n = (size_t)(ve - vs);
    if (n == 0 || n >= sizeof tmp) return def_val;
    memcpy(tmp, vs, n);
    tmp[n] = 0;
    return atoi(tmp);
}

/* ---- debugger global state ---- */

static INIT_ONCE          g_dbg_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION   g_dbg_cs;
static CONDITION_VARIABLE g_dbg_cv_state;
static CONDITION_VARIABLE g_dbg_cv_req;
static CRITICAL_SECTION   g_pipe_write_cs;

static int                g_dbg_bound = 0;
static volatile LONG      g_dbg_config_gen = 1;
static volatile LONG      g_dbg_shutting_down = 0;
static volatile LONG      g_dbg_seq = 1;

static int                g_dbg_attached = 0;
static dap_bp_file        g_bp_files[DAP_MAX_FILES];
static int                g_next_bp_id = 1;
static int                g_bp_total_count = 0;
static int                g_bp_has_high_line = 0;
static uint64_t           g_bp_line_bits[SH_DAP_BITSET_WORDS];

static dap_mod_slot       g_mod_slots[DAP_MAX_MOD_SLOTS];
static dap_mod_slot      *g_hot_slot = NULL;

static int                g_step_mode = SH_DAP_STEP_NONE;
static lua_State         *g_step_L = NULL;
static int                g_step_depth = 0;
static int                g_step_line = 0;
static char               g_step_src[DAP_PATH_CAP];

/* Paused owner-thread state. */
static int                g_paused = 0;
static DWORD              g_paused_tid = 0;
static lua_State         *g_paused_L = NULL;
static shs_mod           *g_paused_mod = NULL;
static int                g_paused_line = 0;
static int                g_paused_depth = 0;
static char               g_paused_src[DAP_PATH_CAP];

/* Cross-thread inspection request slot serviced on the paused owner thread. */
static int                g_req_busy = 0;
static int                g_req_pending = 0;
static int                g_req_done = 0;
static int                g_req_seq = 0;
static char               g_req_cmd[48];
static char              *g_req_args = NULL;
static size_t             g_req_args_len = 0;
static char              *g_req_resp = NULL;

/* Variable handles valid during the current pause stop. */
static dap_var_ref        g_var_refs[DAP_MAX_VAR_REFS];
static int                g_nvar_refs = 0;

/* Watchdog & fast-path telemetry counters. */
static long long          g_qpf = 0;
static long long          g_sim_pause_ticks = 0;
static long long          g_last_compensated_ticks = 0;
static volatile LONG      g_stat_fast_skips = 0;
static volatile LONG      g_stat_getinfo_calls = 0;

static __declspec(thread) int t_in_debug_eval = 0;
static __declspec(thread) int t_eval_hits = 0;

/* Pipe server state. */
static HANDLE             g_pipe_thread = NULL;
static HANDLE             g_pipe_stop_ev = NULL;
static HANDLE             g_pipe_ready_handle = INVALID_HANDLE_VALUE;
static HANDLE             g_active_client_pipe = INVALID_HANDLE_VALUE;
static volatile LONG      g_pipe_listening = 0;
static volatile LONG      g_client_ndjson = 0;

static BOOL CALLBACK dbg_init_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    LARGE_INTEGER f;
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_dbg_cs);
    InitializeConditionVariable(&g_dbg_cv_state);
    InitializeConditionVariable(&g_dbg_cv_req);
    InitializeCriticalSection(&g_pipe_write_cs);
    QueryPerformanceFrequency(&f);
    g_qpf = f.QuadPart ? f.QuadPart : 1;
    return TRUE;
}

static void dbg_ensure_locks(void)
{
    InitOnceExecuteOnce(&g_dbg_once, dbg_init_once_cb, NULL, NULL);
}

static long long dbg_qpc(void)
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

/* ---- source path normalization & matching ---- */

static void dbg_norm_path(const char *in, char *out, size_t cap)
{
    size_t w = 0, i;
    if (!out || !cap) return;
    out[0] = 0;
    if (!in) return;
    if (in[0] == '=' || in[0] == '@') in++;
    while (*in == ' ' || *in == '\t') in++;
    for (i = 0; in[i] && w + 1 < cap; i++) {
        char c = in[i];
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c == '\\' && w > 0 && out[w - 1] == '\\') continue;
        out[w++] = c;
    }
    while (w > 0 && out[w - 1] == '\\') w--;
    out[w] = 0;
}

static int dbg_suffix_seg_match(const char *longer, size_t llen, const char *shorter, size_t slen)
{
    if (!slen || slen > llen) return 0;
    if (memcmp(longer + (llen - slen), shorter, slen) != 0) return 0;
    return (llen == slen) || (longer[llen - slen - 1] == '\\');
}

static int dbg_paths_match_norm(const char *norm_a, const char *norm_b)
{
    size_t la, lb;
    if (!norm_a || !norm_b || !norm_a[0] || !norm_b[0]) return 0;
    la = strlen(norm_a);
    lb = strlen(norm_b);
    if (la >= lb) return dbg_suffix_seg_match(norm_a, la, norm_b, lb);
    return dbg_suffix_seg_match(norm_b, lb, norm_a, la);
}

static const char *dbg_chunk_src(const lua_Debug *ar)
{
    if (ar->source && ar->source[0] == '=') return ar->source + 1;
    if (ar->source && ar->source[0]) return ar->source;
    return ar->short_src;
}

static const char *dbg_basename(const char *path)
{
    const char *p = path ? path : "";
    const char *last = p;
    for (; *p; p++) if (*p == '\\' || *p == '/') last = p + 1;
    return last;
}

/* ---- O(1) bitset compilation & hook management ---- */

static void dbg_rebuild_global_bitset_locked(void)
{
    int f, i;
    memset(g_bp_line_bits, 0, sizeof g_bp_line_bits);
    g_bp_total_count = 0;
    g_bp_has_high_line = 0;
    for (f = 0; f < DAP_MAX_FILES; f++) {
        if (!g_bp_files[f].used) continue;
        for (i = 0; i < g_bp_files[f].count; i++) {
            int ln = g_bp_files[f].bps[i].line;
            if (ln <= 0) continue;
            g_bp_total_count++;
            if (ln < SH_DAP_BITSET_LINES)
                g_bp_line_bits[(unsigned)ln >> 6] |= (1ULL << ((unsigned)ln & 63u));
            else
                g_bp_has_high_line = 1;
        }
    }
    InterlockedIncrement(&g_dbg_config_gen);
}

static dap_mod_slot *dbg_slot_for(shs_mod *m, int create)
{
    int i, free_idx = -1;
    if (!m) return NULL;
    if (g_hot_slot && g_hot_slot->mod == m) return g_hot_slot;
    for (i = 0; i < DAP_MAX_MOD_SLOTS; i++) {
        if (g_mod_slots[i].mod == m) {
            g_hot_slot = &g_mod_slots[i];
            return g_hot_slot;
        }
        if (free_idx < 0 && g_mod_slots[i].mod == NULL) free_idx = i;
    }
    if (!create || free_idx < 0) return NULL;
    memset(&g_mod_slots[free_idx], 0, sizeof g_mod_slots[free_idx]);
    g_mod_slots[free_idx].mod = m;
    g_hot_slot = &g_mod_slots[free_idx];
    return g_hot_slot;
}

static void shs_debug_hook(lua_State *L, lua_Debug *ar);

static void dbg_apply_hook_to_threads(lua_State *mainL, lua_Hook fn, int mask)
{
    int top;
    if (!mainL) return;
    lua_sethook(mainL, fn, mask, SH_SCRIPT_HOOK_STRIDE);
    top = lua_gettop(mainL);
    if (lua_getfield(mainL, LUA_REGISTRYINDEX, SHS_REG_RUNS) == LUA_TTABLE) {
        lua_pushnil(mainL);
        while (lua_next(mainL, -2) != 0) {
            if (lua_isthread(mainL, -2)) {
                lua_State *co = lua_tothread(mainL, -2);
                if (co && co != mainL)
                    lua_sethook(co, fn, mask, SH_SCRIPT_HOOK_STRIDE);
            }
            lua_pop(mainL, 1);
        }
    }
    lua_settop(mainL, top);
}

/* Must run on the script owner thread! */
static void dbg_sync_mod_owner(shs_mod *m)
{
    dap_mod_slot *slot;
    int want_line = 0;
    LONG gen;
    if (!m || !m->L) return;

    EnterCriticalSection(&g_dbg_cs);
    slot = dbg_slot_for(m, 1);
    gen = InterlockedCompareExchange(&g_dbg_config_gen, 0, 0);
    if (slot) {
        memcpy(slot->line_bits, g_bp_line_bits, sizeof slot->line_bits);
        slot->bp_count      = g_bp_total_count;
        slot->has_high_line = g_bp_has_high_line;
        slot->synced_gen    = gen;
        want_line = (!sh_script_dev_locked()) &&
                    (slot->bp_count > 0 || g_step_mode != SH_DAP_STEP_NONE);
        if (want_line != slot->armed) {
            slot->armed = want_line;
            if (want_line)
                dbg_apply_hook_to_threads(m->L, shs_debug_hook, LUA_MASKCOUNT | LUA_MASKLINE);
            else
                dbg_apply_hook_to_threads(m->L, shs_default_hook(), LUA_MASKCOUNT);
        }
    }
    LeaveCriticalSection(&g_dbg_cs);
}

static void dbg_sync_each_cb(shs_mod *m, void *ctx)
{
    (void)ctx;
    dbg_sync_mod_owner(m);
}

static void dbg_on_mod_open(shs_mod *m)
{
    dbg_ensure_locks();
    dbg_sync_mod_owner(m);
}

static void dbg_on_mod_close(shs_mod *m)
{
    dap_mod_slot *slot;
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    slot = dbg_slot_for(m, 0);
    if (slot) {
        if (g_hot_slot == slot) g_hot_slot = NULL;
        memset(slot, 0, sizeof *slot);
    }
    if (g_step_L && m && g_step_L == m->L) {
        g_step_L = NULL;
        g_step_mode = SH_DAP_STEP_NONE;
    }
    LeaveCriticalSection(&g_dbg_cs);
}

static void dbg_before_job(shs_mod *m)
{
    dap_mod_slot *slot;
    LONG gen = InterlockedCompareExchange(&g_dbg_config_gen, 0, 0);
    if (!m || !m->L) return;
    slot = (g_hot_slot && g_hot_slot->mod == m) ? g_hot_slot : dbg_slot_for(m, 1);
    if (!slot || slot->synced_gen != gen || (slot->armed && sh_script_dev_locked()))
        dbg_sync_mod_owner(m);
}

static const sh_script_debug_runtime_ops k_dbg_runtime_ops = {
    dbg_on_mod_open,
    dbg_on_mod_close,
    dbg_before_job
};

/* ---- DAP pipe output framing ---- */

static int pipe_write_overlapped(HANDLE hPipe, const char *buf, DWORD total)
{
    DWORD sent = 0;
    HANDLE hEv;
    if (hPipe == INVALID_HANDLE_VALUE || !buf) return 0;
    hEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!hEv) return 0;
    while (sent < total) {
        OVERLAPPED ov;
        DWORD chunk = 0;
        BOOL ok;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = hEv;
        ResetEvent(hEv);
        ok = WriteFile(hPipe, buf + sent, total - sent, &chunk, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) { CloseHandle(hEv); return 0; }
            if (WaitForSingleObject(hEv, 3000) != WAIT_OBJECT_0) {
                CancelIo(hPipe);
                CloseHandle(hEv);
                return 0;
            }
            if (!GetOverlappedResult(hPipe, &ov, &chunk, FALSE)) { CloseHandle(hEv); return 0; }
        }
        if (chunk == 0) { CloseHandle(hEv); return 0; }
        sent += chunk;
    }
    CloseHandle(hEv);
    return 1;
}

static void dbg_send_pipe_frame(const char *json)
{
    char hdr[64];
    size_t jlen;
    int hlen;
    HANDLE h;
    LONG ndjson;
    if (!json || !json[0]) return;
    jlen = strlen(json);
    ndjson = InterlockedCompareExchange(&g_client_ndjson, 0, 0);
    EnterCriticalSection(&g_pipe_write_cs);
    h = g_active_client_pipe;
    if (h != INVALID_HANDLE_VALUE) {
        if (ndjson) {
            if (pipe_write_overlapped(h, json, (DWORD)jlen))
                (void)pipe_write_overlapped(h, "\n", 1);
        } else {
            hlen = _snprintf_s(hdr, sizeof hdr, _TRUNCATE, "Content-Length: %zu\r\n\r\n", jlen);
            if (hlen > 0 && pipe_write_overlapped(h, hdr, (DWORD)hlen))
                (void)pipe_write_overlapped(h, json, (DWORD)jlen);
        }
    }
    LeaveCriticalSection(&g_pipe_write_cs);
}

static int dbg_next_seq(void)
{
    return (int)InterlockedIncrement(&g_dbg_seq);
}

static char *dbg_make_error_resp(int req_seq, const char *cmd, const char *msg)
{
    dbg_buf b;
    db_init(&b);
    db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":false,\"command\":",
            dbg_next_seq(), req_seq);
    db_json_str(&b, cmd ? cmd : "");
    db_puts(&b, ",\"message\":");
    db_json_str(&b, msg ? msg : "error");
    db_putc(&b, '}');
    return db_take(&b);
}

/* ---- variable references & sandboxed watch evaluation (owner thread only) ---- */

static void dbg_vars_clear_locked(lua_State *L)
{
    g_nvar_refs = 0;
    if (L) {
        int top = lua_gettop(L);
        lua_pushnil(L);
        lua_setfield(L, LUA_REGISTRYINDEX, DAP_REG_TABLES);
        lua_settop(L, top);
    }
}

static int dbg_alloc_var_ref(lua_State *L, int kind, int frame_level, int val_idx)
{
    int id, tbl_slot = 0;
    if (g_nvar_refs + 1 >= DAP_MAX_VAR_REFS) return 0;
    if (kind == VAR_REF_TABLE) {
        int abs_idx = lua_absindex(L, val_idx);
        int top = lua_gettop(L);
        if (lua_getfield(L, LUA_REGISTRYINDEX, DAP_REG_TABLES) != LUA_TTABLE) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, LUA_REGISTRYINDEX, DAP_REG_TABLES);
        }
        tbl_slot = (int)lua_rawlen(L, -1) + 1;
        lua_pushvalue(L, abs_idx);
        lua_rawseti(L, -2, tbl_slot);
        lua_settop(L, top);
    }
    id = ++g_nvar_refs;
    g_var_refs[id].kind        = kind;
    g_var_refs[id].frame_level = frame_level;
    g_var_refs[id].table_idx   = tbl_slot;
    return id;
}

static void dbg_format_lua_value(lua_State *L, int idx, int frame_level,
                                 dbg_buf *val_out, const char **out_type, int *out_ref)
{
    int abs_idx = lua_absindex(L, idx);
    int t = lua_type(L, abs_idx);
    *out_ref = 0;
    switch (t) {
    case LUA_TNIL:
        db_puts(val_out, "nil");
        *out_type = "nil";
        break;
    case LUA_TBOOLEAN:
        db_puts(val_out, lua_toboolean(L, abs_idx) ? "true" : "false");
        *out_type = "boolean";
        break;
    case LUA_TNUMBER:
        if (lua_isinteger(L, abs_idx)) {
            db_putf(val_out, "%lld", (long long)lua_tointeger(L, abs_idx));
            *out_type = "integer";
        } else {
            db_putf(val_out, "%.14g", (double)lua_tonumber(L, abs_idx));
            *out_type = "number";
        }
        break;
    case LUA_TSTRING: {
        size_t slen = 0;
        const char *s = lua_tolstring(L, abs_idx, &slen);
        size_t show = slen > 256 ? 256 : slen;
        db_json_str_n(val_out, s, show);
        if (slen > 256) db_puts(val_out, "...");
        *out_type = "string";
        break;
    }
    case LUA_TTABLE: {
        lua_Integer len = (lua_Integer)lua_rawlen(L, abs_idx);
        db_putf(val_out, "table (len=%lld)", (long long)len);
        *out_type = "table";
        *out_ref = dbg_alloc_var_ref(L, VAR_REF_TABLE, frame_level, abs_idx);
        break;
    }
    case LUA_TUSERDATA: {
        int top = lua_gettop(L);
        const char *s = luaL_tolstring(L, abs_idx, NULL);
        db_puts(val_out, s ? s : "userdata");
        lua_settop(L, top);
        *out_type = "userdata";
        /* Expose an entity userdata's e.state uservalue table when present! */
        if (luaL_testudata(L, abs_idx, SHS_MT_ENTITY) != NULL) {
            *out_type = "entity";
            if (lua_getiuservalue(L, abs_idx, 1) == LUA_TTABLE)
                *out_ref = dbg_alloc_var_ref(L, VAR_REF_TABLE, frame_level, -1);
            lua_settop(L, top);
        }
        break;
    }
    case LUA_TFUNCTION:
        db_puts(val_out, lua_iscfunction(L, abs_idx) ? "function (C)" : "function (Lua)");
        *out_type = "function";
        break;
    case LUA_TTHREAD:
        db_puts(val_out, "thread");
        *out_type = "thread";
        break;
    default:
        db_puts(val_out, lua_typename(L, t));
        *out_type = lua_typename(L, t);
        break;
    }
}

static void dbg_eval_budget_hook(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    if (++t_eval_hits > DAP_EVAL_MAX_HITS)
        luaL_error(L, "watch expression exceeded evaluation step budget");
}

/* Watch environment __index(env, key): upvalue 1 = paused lua_State*, upvalue 2 = frame_level.
 * Resolves locals -> upvalues on the paused thread -> _G. */
static int dbg_watch_env_index(lua_State *eval_L)
{
    lua_State *paused_L = (lua_State *)lua_touserdata(eval_L, lua_upvalueindex(1));
    int frame_level = (int)lua_tointeger(eval_L, lua_upvalueindex(2));
    const char *want = lua_type(eval_L, 2) == LUA_TSTRING ? lua_tostring(eval_L, 2) : NULL;
    lua_Debug ar;
    if (paused_L && want && frame_level >= 0 && lua_getstack(paused_L, frame_level, &ar)) {
        int ptop = lua_gettop(paused_L);
        int i, found = 0;
        const char *name;
        for (i = 1; (name = lua_getlocal(paused_L, &ar, i)) != NULL; i++) {
            if (name[0] != '(' && strcmp(name, want) == 0) {
                if (found) lua_remove(paused_L, -2);
                found = 1;
            } else {
                lua_pop(paused_L, 1);
            }
        }
        if (found) {
            lua_xmove(paused_L, eval_L, 1);
            lua_settop(paused_L, ptop);
            return 1;
        }

        if (lua_getinfo(paused_L, "f", &ar)) {
            int fn_idx = lua_gettop(paused_L);
            for (i = 1; (name = lua_getupvalue(paused_L, fn_idx, i)) != NULL; i++) {
                if (strcmp(name, want) == 0) {
                    lua_xmove(paused_L, eval_L, 1);
                    lua_settop(paused_L, ptop);
                    return 1;
                }
                lua_pop(paused_L, 1);
            }
        }
        lua_settop(paused_L, ptop);
    }
    lua_rawgeti(eval_L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pushvalue(eval_L, 2);
    lua_gettable(eval_L, -2);
    return 1;
}

static int dbg_watch_env_newindex(lua_State *L)
{
    return luaL_error(L, "debugger watch expressions are read-only");
}

/* Evaluate `expr` in `frame_level` on an isolated child thread `eval_L` (where allowhook == 1
 * even while `L` is inside luaD_hook with L->allowhook == 0) without tripping the mod's watchdog.
 * On success returns 1 and pushes 1 result onto L; on failure returns 0 and pushes error string. */
static int dbg_eval_in_frame(lua_State *L, shs_mod *m, const char *expr, int frame_level)
{
    int base = lua_gettop(L);
    lua_State *eval_L;
    size_t elen = expr ? strlen(expr) : 0;
    char *ret_buf;
    int status;
    int prev_stop = m ? m->stop : -1;
    char *prev_err_file = (m && m->err_file) ? _strdup(m->err_file) : NULL;
    int prev_err_line = m ? m->err_line : 0;

    if (!expr || !elen) {
        free(prev_err_file);
        lua_pushliteral(L, "empty expression");
        return 0;
    }

    eval_L = lua_newthread(L); /* anchored at base + 1 on L */
    ret_buf = (char *)malloc(elen + 8);
    if (!ret_buf) {
        lua_settop(L, base);
        free(prev_err_file);
        lua_pushliteral(L, "out of memory");
        return 0;
    }
    memcpy(ret_buf, "return ", 7);
    memcpy(ret_buf + 7, expr, elen + 1);
    status = luaL_loadbufferx(eval_L, ret_buf, elen + 7, "=watch", "t");
    free(ret_buf);
    if (status != LUA_OK) {
        lua_settop(eval_L, 0);
        status = luaL_loadbufferx(eval_L, expr, elen, "=watch", "t");
    }
    if (status != LUA_OK) {
        const char *err = lua_tostring(eval_L, -1);
        char *copy = _strdup(err ? err : "compile error");
        lua_settop(L, base);
        lua_pushstring(L, copy ? copy : "compile error");
        free(copy);
        free(prev_err_file);
        return 0;
    }

    /* Bind sandboxed read-only frame _ENV as upvalue 1 when the chunk uses _ENV. */
    lua_newtable(eval_L); /* env */
    lua_newtable(eval_L); /* metatable */
    lua_pushlightuserdata(eval_L, (void *)L);
    lua_pushinteger(eval_L, frame_level >= 0 ? frame_level : 0);
    lua_pushcclosure(eval_L, dbg_watch_env_index, 2);
    lua_setfield(eval_L, -2, "__index");
    lua_pushcfunction(eval_L, dbg_watch_env_newindex);
    lua_setfield(eval_L, -2, "__newindex");
    lua_setmetatable(eval_L, -2);
    if (!lua_setupvalue(eval_L, -2, 1))
        lua_pop(eval_L, 1);

    t_in_debug_eval = 1;
    t_eval_hits = 0;
    lua_sethook(eval_L, dbg_eval_budget_hook, LUA_MASKCOUNT, DAP_EVAL_STRIDE);
    status = lua_pcall(eval_L, 0, 1, 0);
    lua_sethook(eval_L, NULL, 0, 0);
    t_in_debug_eval = 0;

    if (m) {
        if (prev_stop < 0) m->stop = -1;
        free(m->err_file);
        m->err_file = prev_err_file;
        m->err_line = prev_err_line;
    } else {
        free(prev_err_file);
    }

    if (status != LUA_OK) {
        const char *err = lua_tostring(eval_L, -1);
        char *copy = _strdup(err ? err : "evaluation error");
        lua_settop(L, base);
        lua_pushstring(L, copy ? copy : "evaluation error");
        free(copy);
        return 0;
    }
    lua_xmove(eval_L, L, 1);
    lua_remove(L, base + 1); /* pop eval_L, keep result at base + 1 */
    return 1;
}

static char *dbg_exec_paused_cmd_owner(lua_State *L, shs_mod *m, int req_seq,
                                       const char *cmd, const char *args_s, const char *args_e)
{
    dbg_buf b;
    if (!strcmp(cmd, "stackTrace")) {
        int start_frame = js_get_int(args_s, args_e, "startFrame", 0);
        int max_levels  = js_get_int(args_s, args_e, "levels", 64);
        int level, emitted = 0, total = 0;
        lua_Debug ar;
        if (start_frame < 0) start_frame = 0;
        if (max_levels <= 0) max_levels = 64;

        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"stackTrace\",\"body\":{\"stackFrames\":[",
                dbg_next_seq(), req_seq);
        for (level = 0; lua_getstack(L, level, &ar); level++) {
            const char *src, *fname;
            int ln;
            if (!lua_getinfo(L, "nSl", &ar)) continue;
            total++;
            if (level < start_frame || emitted >= max_levels) continue;
            src = dbg_chunk_src(&ar);
            fname = (ar.name && ar.name[0]) ? ar.name
                  : (ar.what && ar.what[0] == 'm') ? "(main)"
                  : (ar.what && ar.what[0] == 'C') ? "(C)" : "(function)";
            ln = ar.currentline > 0 ? ar.currentline : (ar.linedefined > 0 ? ar.linedefined : 0);
            if (emitted > 0) db_putc(&b, ',');
            db_putf(&b, "{\"id\":%d,\"name\":", level + 1);
            db_json_str(&b, fname);
            db_puts(&b, ",\"source\":{\"name\":");
            db_json_str(&b, dbg_basename(src));
            db_puts(&b, ",\"path\":");
            db_json_str(&b, src);
            db_putf(&b, "},\"line\":%d,\"column\":1}", ln);
            emitted++;
        }
        db_putf(&b, "],\"totalFrames\":%d}}", total);
        return db_take(&b);
    }

    if (!strcmp(cmd, "scopes")) {
        int frame_id = js_get_int(args_s, args_e, "frameId", 1);
        int level = frame_id > 0 ? frame_id - 1 : 0;
        lua_Debug ar;
        int ref_loc, ref_up;
        if (!lua_getstack(L, level, &ar))
            return dbg_make_error_resp(req_seq, cmd, "invalid frameId");
        ref_loc = dbg_alloc_var_ref(L, VAR_REF_LOCALS, level, 0);
        ref_up  = dbg_alloc_var_ref(L, VAR_REF_UPVALUES, level, 0);
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"scopes\",\"body\":{\"scopes\":["
                    "{\"name\":\"Locals\",\"variablesReference\":%d,\"expensive\":false},"
                    "{\"name\":\"Upvalues\",\"variablesReference\":%d,\"expensive\":false}"
                    "]}}",
                dbg_next_seq(), req_seq, ref_loc, ref_up);
        return db_take(&b);
    }

    if (!strcmp(cmd, "variables")) {
        int vref = js_get_int(args_s, args_e, "variablesReference", 0);
        int emitted = 0;
        int top = lua_gettop(L);
        dap_var_ref ref;
        if (vref <= 0 || vref > g_nvar_refs)
            return dbg_make_error_resp(req_seq, cmd, "unknown variablesReference");
        ref = g_var_refs[vref];
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"variables\",\"body\":{\"variables\":[",
                dbg_next_seq(), req_seq);

        if (ref.kind == VAR_REF_LOCALS) {
            lua_Debug ar;
            if (lua_getstack(L, ref.frame_level, &ar)) {
                int i;
                const char *name;
                for (i = 1; (name = lua_getlocal(L, &ar, i)) != NULL; i++) {
                    if (name[0] != '(') {
                        dbg_buf vb;
                        const char *vtype = "";
                        int child_ref = 0;
                        db_init(&vb);
                        dbg_format_lua_value(L, -1, ref.frame_level, &vb, &vtype, &child_ref);
                        if (emitted++ > 0) db_putc(&b, ',');
                        db_puts(&b, "{\"name\":");
                        db_json_str(&b, name);
                        db_puts(&b, ",\"value\":");
                        db_json_str(&b, vb.data ? vb.data : "");
                        db_puts(&b, ",\"type\":");
                        db_json_str(&b, vtype);
                        db_putf(&b, ",\"variablesReference\":%d}", child_ref);
                        db_free(&vb);
                    }
                    lua_pop(L, 1);
                }
            }
        } else if (ref.kind == VAR_REF_UPVALUES) {
            lua_Debug ar;
            if (lua_getstack(L, ref.frame_level, &ar) && lua_getinfo(L, "f", &ar)) {
                int fn_idx = lua_gettop(L), i;
                const char *name;
                for (i = 1; (name = lua_getupvalue(L, fn_idx, i)) != NULL; i++) {
                    dbg_buf vb;
                    const char *vtype = "";
                    int child_ref = 0;
                    db_init(&vb);
                    dbg_format_lua_value(L, -1, ref.frame_level, &vb, &vtype, &child_ref);
                    if (emitted++ > 0) db_putc(&b, ',');
                    db_puts(&b, "{\"name\":");
                    db_json_str(&b, name);
                    db_puts(&b, ",\"value\":");
                    db_json_str(&b, vb.data ? vb.data : "");
                    db_puts(&b, ",\"type\":");
                    db_json_str(&b, vtype);
                    db_putf(&b, ",\"variablesReference\":%d}", child_ref);
                    db_free(&vb);
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
        } else if (ref.kind == VAR_REF_TABLE) {
            if (lua_getfield(L, LUA_REGISTRYINDEX, DAP_REG_TABLES) == LUA_TTABLE &&
                lua_rawgeti(L, -1, ref.table_idx) == LUA_TTABLE) {
                int tbl_idx = lua_gettop(L), count = 0;
                lua_pushnil(L);
                while (lua_next(L, tbl_idx) != 0) {
                    if (count++ < 64) {
                        char kbuf[96];
                        dbg_buf vb;
                        const char *vtype = "";
                        int child_ref = 0;
                        if (lua_type(L, -2) == LUA_TSTRING)
                            strncpy_s(kbuf, sizeof kbuf, lua_tostring(L, -2), _TRUNCATE);
                        else if (lua_isinteger(L, -2))
                            _snprintf_s(kbuf, sizeof kbuf, _TRUNCATE, "[%lld]", (long long)lua_tointeger(L, -2));
                        else
                            _snprintf_s(kbuf, sizeof kbuf, _TRUNCATE, "<%s>", luaL_typename(L, -2));

                        db_init(&vb);
                        dbg_format_lua_value(L, -1, ref.frame_level, &vb, &vtype, &child_ref);
                        if (emitted++ > 0) db_putc(&b, ',');
                        db_puts(&b, "{\"name\":");
                        db_json_str(&b, kbuf);
                        db_puts(&b, ",\"value\":");
                        db_json_str(&b, vb.data ? vb.data : "");
                        db_puts(&b, ",\"type\":");
                        db_json_str(&b, vtype);
                        db_putf(&b, ",\"variablesReference\":%d}", child_ref);
                        db_free(&vb);
                    }
                    lua_pop(L, 1);
                }
            }
        }
        lua_settop(L, top);
        db_puts(&b, "]}}");
        return db_take(&b);
    }

    if (!strcmp(cmd, "evaluate")) {
        char expr[512];
        int frame_id = js_get_int(args_s, args_e, "frameId", 1);
        int level = frame_id > 0 ? frame_id - 1 : 0;
        int top = lua_gettop(L);
        dbg_buf vb;
        const char *vtype = "";
        int child_ref = 0;
        char *resp;

        if (!js_get_str(args_s, args_e, "expression", expr, sizeof expr) || !expr[0])
            return dbg_make_error_resp(req_seq, cmd, "evaluate requires an expression");
        if (!dbg_eval_in_frame(L, m, expr, level)) {
            const char *err = lua_tostring(L, -1);
            resp = dbg_make_error_resp(req_seq, cmd, err ? err : "evaluation error");
            lua_settop(L, top);
            return resp;
        }
        db_init(&vb);
        dbg_format_lua_value(L, -1, level, &vb, &vtype, &child_ref);
        lua_settop(L, top);

        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"evaluate\",\"body\":{\"result\":",
                dbg_next_seq(), req_seq);
        db_json_str(&b, vb.data ? vb.data : "");
        db_puts(&b, ",\"type\":");
        db_json_str(&b, vtype);
        db_putf(&b, ",\"variablesReference\":%d}}", child_ref);
        db_free(&vb);
        return db_take(&b);
    }

    return dbg_make_error_resp(req_seq, cmd, "unsupported paused request");
}

/* ---- Lua 5.4.9 line + count hook & watchdog pause compensation ---- */

static int dbg_stack_depth(lua_State *L)
{
    lua_Debug ar;
    int d = 0;
    while (lua_getstack(L, d, &ar)) d++;
    return d;
}

static dap_bp *dbg_find_matching_bp_locked(const char *norm_src, int line)
{
    int f, i;
    for (f = 0; f < DAP_MAX_FILES; f++) {
        if (!g_bp_files[f].used) continue;
        if (!dbg_paths_match_norm(norm_src, g_bp_files[f].norm)) continue;
        for (i = 0; i < g_bp_files[f].count; i++) {
            if (g_bp_files[f].bps[i].line == line)
                return &g_bp_files[f].bps[i];
        }
    }
    return NULL;
}

static void shs_debug_hook(lua_State *L, lua_Debug *ar)
{
    shs_mod *m;
    dap_mod_slot *slot;
    int ln, step_mode, depth = 0;
    const char *src = NULL;
    char norm_src[DAP_PATH_CAP];
    const char *stop_reason = NULL;
    int hit_bp_id = 0;

    if (ar->event == LUA_HOOKCOUNT) {
        shs_count_hook_step(L, ar);
        return;
    }
    if (ar->event != LUA_HOOKLINE || t_in_debug_eval) return;

    m = shs_mod_of(L);
    if (!m) return;

    if (sh_script_dev_locked()) {
        dbg_apply_hook_to_threads(m->L ? m->L : L, shs_default_hook(), LUA_MASKCOUNT);
        return;
    }

    ln = ar->currentline;
    if (ln <= 0) return;

    slot = (g_hot_slot && g_hot_slot->mod == m) ? g_hot_slot : NULL;
    step_mode = g_step_mode;

    /* Zero-getinfo O(1) fast-path when running freely without active single-stepping:
     * lines < 8192 check a single bit in slot->line_bits[128] before calling lua_getinfo. */
    if (step_mode == SH_DAP_STEP_NONE) {
        if (slot) {
            if (ln < SH_DAP_BITSET_LINES) {
                if ((slot->line_bits[(unsigned)ln >> 6] & (1ULL << ((unsigned)ln & 63u))) == 0) {
                    InterlockedIncrement(&g_stat_fast_skips);
                    return;
                }
            } else if (!slot->has_high_line) {
                InterlockedIncrement(&g_stat_fast_skips);
                return;
            }
        } else if (ln < SH_DAP_BITSET_LINES &&
                   (g_bp_line_bits[(unsigned)ln >> 6] & (1ULL << ((unsigned)ln & 63u))) == 0) {
            InterlockedIncrement(&g_stat_fast_skips);
            return;
        }
    }

    InterlockedIncrement(&g_stat_getinfo_calls);
    if (!lua_getinfo(L, "Sl", ar)) return;
    src = dbg_chunk_src(ar);
    if (!src || !src[0] || (ar->what && ar->what[0] == 'C')) return;
    dbg_norm_path(src, norm_src, sizeof norm_src);

    EnterCriticalSection(&g_dbg_cs);
    if (sh_script_dev_locked() || InterlockedCompareExchange(&g_dbg_shutting_down, 0, 0) != 0) {
        LeaveCriticalSection(&g_dbg_cs);
        dbg_sync_mod_owner(m);
        return;
    }

    /* 1. Check armed file/line breakpoint (and optional condition). */
    {
        dap_bp *bp = dbg_find_matching_bp_locked(norm_src, ln);
        if (bp) {
            char cond[DAP_COND_CAP];
            int bp_id = bp->id;
            strncpy_s(cond, sizeof cond, bp->condition, _TRUNCATE);
            if (cond[0]) {
                int top = lua_gettop(L);
                int truthy = 0;
                LeaveCriticalSection(&g_dbg_cs);
                if (dbg_eval_in_frame(L, m, cond, 0))
                    truthy = lua_toboolean(L, -1);
                lua_settop(L, top);
                EnterCriticalSection(&g_dbg_cs);
                if (truthy && !sh_script_dev_locked()) {
                    bp = dbg_find_matching_bp_locked(norm_src, ln);
                    if (bp) bp->hits++;
                    stop_reason = "breakpoint";
                    hit_bp_id = bp_id;
                }
            } else {
                bp->hits++;
                stop_reason = "breakpoint";
                hit_bp_id = bp_id;
            }
        }
    }

    /* 2. Check active stepping / pause mode when no breakpoint fired on this line. */
    if (!stop_reason && g_step_mode != SH_DAP_STEP_NONE) {
        depth = dbg_stack_depth(L);
        if (g_step_mode == SH_DAP_STEP_PAUSE) {
            stop_reason = "pause";
        } else if (g_step_mode == SH_DAP_STEP_IN) {
            if (L != g_step_L || depth != g_step_depth || ln != g_step_line || strcmp(norm_src, g_step_src) != 0)
                stop_reason = "step";
        } else if (g_step_mode == SH_DAP_STEP_NEXT) {
            if (L == g_step_L && depth <= g_step_depth &&
                (depth < g_step_depth || ln != g_step_line || strcmp(norm_src, g_step_src) != 0))
                stop_reason = "step";
        } else if (g_step_mode == SH_DAP_STEP_OUT) {
            if (L == g_step_L && depth < g_step_depth)
                stop_reason = "step";
        }
    }

    if (!stop_reason) {
        LeaveCriticalSection(&g_dbg_cs);
        return;
    }

    /* Enter paused breakpoint loop with mandatory R-010 5.1.3 watchdog clock compensation. */
    {
        long long t_pause = dbg_qpc();
        dbg_buf ev;

        if (!depth) depth = dbg_stack_depth(L);
        g_step_mode    = SH_DAP_STEP_NONE;
        g_paused       = 1;
        g_paused_tid   = GetCurrentThreadId();
        g_paused_L     = L;
        g_paused_mod   = m;
        g_paused_line  = ln;
        g_paused_depth = depth;
        strncpy_s(g_paused_src, sizeof g_paused_src, norm_src, _TRUNCATE);
        dbg_vars_clear_locked(L);

        db_init(&ev);
        db_putf(&ev, "{\"seq\":%d,\"type\":\"event\",\"event\":\"stopped\",\"body\":{\"reason\":",
                dbg_next_seq());
        db_json_str(&ev, stop_reason);
        db_puts(&ev, ",\"threadId\":1,\"allThreadsStopped\":true");
        if (hit_bp_id > 0) db_putf(&ev, ",\"hitBreakpointIds\":[%d]", hit_bp_id);
        db_puts(&ev, "}}");
        if (ev.data) dbg_send_pipe_frame(ev.data);
        db_free(&ev);

        WakeAllConditionVariable(&g_dbg_cv_state);

        while (g_paused &&
               !sh_script_dev_locked() &&
               InterlockedCompareExchange(&g_dbg_shutting_down, 0, 0) == 0) {
            if (g_req_pending) {
                char cmd_copy[48];
                char *args_copy = g_req_args;
                size_t args_len = g_req_args_len;
                int rseq        = g_req_seq;
                char *resp;
                strncpy_s(cmd_copy, sizeof cmd_copy, g_req_cmd, _TRUNCATE);
                g_req_pending = 0;

                resp = dbg_exec_paused_cmd_owner(L, m, rseq, cmd_copy,
                                                 args_copy ? args_copy : "{}",
                                                 args_copy ? args_copy + args_len : "{}" + 2);
                g_req_resp = resp;
                g_req_done = 1;
                WakeAllConditionVariable(&g_dbg_cv_req);
                continue;
            }
            SleepConditionVariableCS(&g_dbg_cv_state, &g_dbg_cs, 40);
        }

        dbg_vars_clear_locked(L);
        g_paused     = 0;
        g_paused_tid = 0;
        g_paused_L   = NULL;
        g_paused_mod = NULL;
        if (g_req_pending) {
            g_req_resp    = dbg_make_error_resp(g_req_seq, g_req_cmd, "VM resumed before inspection completed");
            g_req_pending = 0;
            g_req_done    = 1;
            WakeAllConditionVariable(&g_dbg_cv_req);
        }

        {
            long long real_pause = dbg_qpc() - t_pause;
            long long sim_pause  = g_sim_pause_ticks;
            long long total_comp;
            g_sim_pause_ticks = 0;
            if (real_pause < 0) real_pause = 0;
            total_comp = real_pause + (sim_pause > 0 ? sim_pause : 0);
            if (total_comp > 0) {
                m->wall_start += total_comp;
                g_last_compensated_ticks = total_comp;
            }
            if (real_pause > 0) {
                m->frame_ticks -= real_pause;
            }
        }
        WakeAllConditionVariable(&g_dbg_cv_state);
    }
    LeaveCriticalSection(&g_dbg_cs);

    /* Re-sync hook mask immediately on resume (restores pure LUA_MASKCOUNT when detached/0 BPs). */
    dbg_sync_mod_owner(m);
}

/* ---- public breakpoint & telemetry APIs ---- */

int sh_script_debug_set_breakpoints(const char *source_path, const sh_dap_bp_spec *specs, int count)
{
    char norm[DAP_PATH_CAP];
    int f, target = -1, free_slot = -1, added = 0;
    dbg_ensure_locks();
    if (sh_script_dev_locked()) return -1;
    if (!source_path || !source_path[0] || count < 0) return -1;
    dbg_norm_path(source_path, norm, sizeof norm);
    if (!norm[0]) return -1;

    EnterCriticalSection(&g_dbg_cs);
    for (f = 0; f < DAP_MAX_FILES; f++) {
        if (g_bp_files[f].used && strcmp(g_bp_files[f].norm, norm) == 0) { target = f; break; }
        if (free_slot < 0 && !g_bp_files[f].used) free_slot = f;
    }
    if (count == 0) {
        if (target >= 0) memset(&g_bp_files[target], 0, sizeof g_bp_files[target]);
    } else {
        int i;
        if (target < 0) target = free_slot;
        if (target < 0) {
            LeaveCriticalSection(&g_dbg_cs);
            return -1;
        }
        memset(&g_bp_files[target], 0, sizeof g_bp_files[target]);
        g_bp_files[target].used = 1;
        strncpy_s(g_bp_files[target].path, sizeof g_bp_files[target].path, source_path, _TRUNCATE);
        strncpy_s(g_bp_files[target].norm, sizeof g_bp_files[target].norm, norm, _TRUNCATE);
        for (i = 0; i < count && added < DAP_MAX_BPS_PER_FILE; i++) {
            if (!specs || specs[i].line <= 0) continue;
            g_bp_files[target].bps[added].id   = g_next_bp_id++;
            g_bp_files[target].bps[added].line = specs[i].line;
            g_bp_files[target].bps[added].hits = 0;
            strncpy_s(g_bp_files[target].bps[added].condition,
                      sizeof g_bp_files[target].bps[added].condition,
                      specs[i].condition ? specs[i].condition : "", _TRUNCATE);
            added++;
        }
        g_bp_files[target].count = added;
        if (added == 0) memset(&g_bp_files[target], 0, sizeof g_bp_files[target]);
    }
    dbg_rebuild_global_bitset_locked();
    LeaveCriticalSection(&g_dbg_cs);

    if (sh_script_on_owner_thread())
        shs_for_each_mod(dbg_sync_each_cb, NULL);
    return added;
}

void sh_script_debug_clear_all_breakpoints(void)
{
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    memset(g_bp_files, 0, sizeof g_bp_files);
    dbg_rebuild_global_bitset_locked();
    LeaveCriticalSection(&g_dbg_cs);
    if (sh_script_on_owner_thread())
        shs_for_each_mod(dbg_sync_each_cb, NULL);
}

int sh_script_debug_breakpoint_count(void)
{
    int n;
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    n = g_bp_total_count;
    LeaveCriticalSection(&g_dbg_cs);
    return n;
}

static void dbg_append_wire_stats_body(dbg_buf *b)
{
    sh_net_wire_stats st;
    int p, first = 1;
    sh_script_net_get_wire_stats(&st);
    db_puts(b, "{\"wireByte\":\"0x32\"");
    db_putf(b, ",\"txQueueCapBytes\":%u", st.tx_queue_cap);
    db_putf(b, ",\"unackedThrottleBytes\":%u", st.unacked_throttle);
    db_putf(b, ",\"unackedDropCliffBytes\":%u", st.unacked_drop_cliff);
    db_putf(b, ",\"rxWindowCapBytes\":%u", st.rx_budget_cap);
    db_putf(b, ",\"maxGlobalVars\":%u,\"activeGlobalVars\":%u", st.max_global_vars, st.active_global_vars);
    db_putf(b, ",\"maxEntityVars\":%u,\"activeEntityVars\":%u", st.max_entity_vars, st.active_entity_vars);
    db_putf(b, ",\"activeListeners\":%u,\"rxQueueFrames\":%u", st.active_listeners, st.rx_queue_frames);
    db_putf(b, ",\"batchPackets\":%u,\"batchCoalescedFrames\":%u", st.batch_packets, st.batch_coalesced_frames);
    db_putf(b, ",\"hostTxQueueBytes\":%u,\"hostTxQueueFrames\":%u,\"hostUnackedBytes\":%d",
            st.host_tx_queue_bytes, st.host_tx_queue_frames, st.host_unacked_bytes);
    db_putf(b, ",\"connectedPeers\":%d,\"peers\":[", st.connected_peers);
    for (p = 0; p < SH_NET_MAX_PEERS; p++) {
        const sh_net_peer_wire_stats *pw = &st.peers[p];
        if (!pw->connected && pw->tx_queue_bytes == 0 && pw->rx_window_bytes == 0 && p >= 4)
            continue;
        if (!first) db_putc(b, ',');
        first = 0;
        db_putf(b, "{\"peer\":%d,\"connected\":%s,\"txQueueBytes\":%u,\"txQueueCapBytes\":%u,"
                   "\"txQueueFrames\":%u,\"unackedBytes\":%d,\"unackedDropCliffBytes\":%u,"
                   "\"rxWindowBytes\":%u,\"syncPending\":%s}",
                pw->peer, pw->connected ? "true" : "false",
                pw->tx_queue_bytes, st.tx_queue_cap,
                pw->tx_queue_frames, pw->unacked_bytes, st.unacked_drop_cliff,
                pw->rx_window_bytes, pw->sync_pending ? "true" : "false");
    }
    db_puts(b, "]}");
}

char *sh_script_debug_net_wire_stats_json(void)
{
    dbg_buf b;
    db_init(&b);
    dbg_append_wire_stats_body(&b);
    return db_take(&b);
}

/* ---- DAP JSON request router ---- */

static void dbg_commit_resume(void)
{
    EnterCriticalSection(&g_dbg_cs);
    if (g_paused) {
        g_paused = 0;
        WakeAllConditionVariable(&g_dbg_cv_state);
    }
    LeaveCriticalSection(&g_dbg_cs);
}

static char *dbg_handle_dap_json_ex(const char *req_json, size_t req_len,
                                    char **out_event_json, int *out_resume_vm)
{
    const char *end, *args_s = NULL, *args_e = NULL;
    char cmd[64];
    int req_seq;
    dbg_buf b;

    if (out_event_json) *out_event_json = NULL;
    if (out_resume_vm)  *out_resume_vm = 0;
    dbg_ensure_locks();
    if (!req_json || !req_len)
        return dbg_make_error_resp(0, "", "empty DAP request");
    end = req_json + req_len;
    req_seq = js_get_int(req_json, end, "seq", 0);
    if (!js_get_str(req_json, end, "command", cmd, sizeof cmd) || !cmd[0])
        return dbg_make_error_resp(req_seq, "", "missing DAP command");
    if (!js_find_field(req_json, end, "arguments", &args_s, &args_e)) {
        args_s = "{}";
        args_e = args_s + 2;
    }

    /* netWireStats is read-only telemetry; every interactive debug command enforces solo-dev lock. */
    if (!strcmp(cmd, "netWireStats")) {
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"netWireStats\",\"body\":",
                dbg_next_seq(), req_seq);
        dbg_append_wire_stats_body(&b);
        db_putc(&b, '}');
        return db_take(&b);
    }

    if (!strcmp(cmd, "disconnect")) {
        EnterCriticalSection(&g_dbg_cs);
        g_dbg_attached = 0;
        g_step_mode    = SH_DAP_STEP_NONE;
        g_step_L       = NULL;
        memset(g_bp_files, 0, sizeof g_bp_files);
        dbg_rebuild_global_bitset_locked();
        if (g_paused) {
            if (out_resume_vm) *out_resume_vm = 1;
            else {
                g_paused = 0;
                WakeAllConditionVariable(&g_dbg_cv_state);
            }
        }
        LeaveCriticalSection(&g_dbg_cs);
        if (sh_script_on_owner_thread())
            shs_for_each_mod(dbg_sync_each_cb, NULL);
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"disconnect\",\"body\":{}}",
                dbg_next_seq(), req_seq);
        return db_take(&b);
    }

    if (sh_script_dev_locked()) {
        return dbg_make_error_resp(req_seq, cmd,
            "Snapmap+ Lua debugger is locked in client realm or multi-peer sessions");
    }

    if (!strcmp(cmd, "initialize")) {
        dbg_buf ev;
        db_init(&ev);
        db_putf(&ev, "{\"seq\":%d,\"type\":\"event\",\"event\":\"initialized\",\"body\":{}}",
                dbg_next_seq());
        if (out_event_json) *out_event_json = db_take(&ev);
        else db_free(&ev);

        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"initialize\",\"body\":{"
                    "\"supportsConfigurationDoneRequest\":true,"
                    "\"supportsConditionalBreakpoints\":true,"
                    "\"supportsEvaluateForHovers\":true,"
                    "\"supportsSingleThreadExecutionRequests\":true"
                    "}}",
                dbg_next_seq(), req_seq);
        return db_take(&b);
    }

    if (!strcmp(cmd, "attach") || !strcmp(cmd, "launch")) {
        EnterCriticalSection(&g_dbg_cs);
        g_dbg_attached = 1;
        InterlockedIncrement(&g_dbg_config_gen);
        LeaveCriticalSection(&g_dbg_cs);
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":",
                dbg_next_seq(), req_seq);
        db_json_str(&b, cmd);
        db_puts(&b, ",\"body\":{}}");
        return db_take(&b);
    }

    if (!strcmp(cmd, "configurationDone")) {
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"configurationDone\",\"body\":{}}",
                dbg_next_seq(), req_seq);
        return db_take(&b);
    }

    if (!strcmp(cmd, "threads")) {
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"threads\",\"body\":{\"threads\":["
                    "{\"id\":1,\"name\":\"Snapmap+ Lua Game Thread\"}"
                    "]}}",
                dbg_next_seq(), req_seq);
        return db_take(&b);
    }

    if (!strcmp(cmd, "setBreakpoints")) {
        const char *src_s, *src_e, *bps_s, *bps_e;
        char path[DAP_PATH_CAP];
        sh_dap_bp_spec specs[DAP_MAX_BPS_PER_FILE];
        char conds[DAP_MAX_BPS_PER_FILE][DAP_COND_CAP];
        int nspecs = 0, verified, i;

        path[0] = 0;
        if (js_find_field(args_s, args_e, "source", &src_s, &src_e)) {
            if (!js_get_str(src_s, src_e, "path", path, sizeof path))
                (void)js_get_str(src_s, src_e, "name", path, sizeof path);
        }
        if (!path[0])
            return dbg_make_error_resp(req_seq, cmd, "setBreakpoints requires source.path or source.name");

        if (js_find_field(args_s, args_e, "breakpoints", &bps_s, &bps_e)) {
            const char *p = js_ws(bps_s, bps_e);
            if (p < bps_e && *p == '[') {
                p++;
                while (p < bps_e && nspecs < DAP_MAX_BPS_PER_FILE) {
                    const char *es, *ee;
                    p = js_ws(p, bps_e);
                    if (p >= bps_e || *p == ']') break;
                    if (*p == ',') { p++; continue; }
                    es = p;
                    ee = js_skip_value(p, bps_e);
                    specs[nspecs].line = js_get_int(es, ee, "line", 0);
                    conds[nspecs][0] = 0;
                    (void)js_get_str(es, ee, "condition", conds[nspecs], DAP_COND_CAP);
                    specs[nspecs].condition = conds[nspecs];
                    if (specs[nspecs].line > 0) nspecs++;
                    p = ee;
                }
            }
        }

        verified = sh_script_debug_set_breakpoints(path, specs, nspecs);
        if (verified < 0)
            return dbg_make_error_resp(req_seq, cmd, "unable to set breakpoints");

        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"setBreakpoints\",\"body\":{\"breakpoints\":[",
                dbg_next_seq(), req_seq);
        EnterCriticalSection(&g_dbg_cs);
        {
            char norm[DAP_PATH_CAP];
            int f, emitted = 0;
            dbg_norm_path(path, norm, sizeof norm);
            for (f = 0; f < DAP_MAX_FILES; f++) {
                if (!g_bp_files[f].used || strcmp(g_bp_files[f].norm, norm) != 0) continue;
                for (i = 0; i < g_bp_files[f].count; i++) {
                    if (emitted++ > 0) db_putc(&b, ',');
                    db_putf(&b, "{\"id\":%d,\"verified\":true,\"line\":%d}",
                            g_bp_files[f].bps[i].id, g_bp_files[f].bps[i].line);
                }
                break;
            }
        }
        LeaveCriticalSection(&g_dbg_cs);
        db_puts(&b, "]}}");
        return db_take(&b);
    }

    if (!strcmp(cmd, "pause")) {
        EnterCriticalSection(&g_dbg_cs);
        g_dbg_attached = 1;
        g_step_mode    = SH_DAP_STEP_PAUSE;
        InterlockedIncrement(&g_dbg_config_gen);
        LeaveCriticalSection(&g_dbg_cs);
        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":\"pause\",\"body\":{}}",
                dbg_next_seq(), req_seq);
        return db_take(&b);
    }

    if (!strcmp(cmd, "continue") || !strcmp(cmd, "next") ||
        !strcmp(cmd, "stepIn")   || !strcmp(cmd, "stepOut")) {
        int mode = SH_DAP_STEP_NONE;
        if (!strcmp(cmd, "next"))         mode = SH_DAP_STEP_NEXT;
        else if (!strcmp(cmd, "stepIn"))  mode = SH_DAP_STEP_IN;
        else if (!strcmp(cmd, "stepOut")) mode = SH_DAP_STEP_OUT;

        EnterCriticalSection(&g_dbg_cs);
        g_step_mode = mode;
        if (mode != SH_DAP_STEP_NONE && g_paused) {
            g_step_L     = g_paused_L;
            g_step_depth = g_paused_depth;
            g_step_line  = g_paused_line;
            strncpy_s(g_step_src, sizeof g_step_src, g_paused_src, _TRUNCATE);
        } else {
            g_step_L = NULL;
        }
        InterlockedIncrement(&g_dbg_config_gen);
        if (g_paused) {
            if (out_resume_vm) *out_resume_vm = 1;
            else {
                g_paused = 0;
                WakeAllConditionVariable(&g_dbg_cv_state);
            }
        }
        LeaveCriticalSection(&g_dbg_cs);

        db_init(&b);
        db_putf(&b, "{\"seq\":%d,\"type\":\"response\",\"request_seq\":%d,\"success\":true,"
                    "\"command\":",
                dbg_next_seq(), req_seq);
        db_json_str(&b, cmd);
        if (mode == SH_DAP_STEP_NONE)
            db_puts(&b, ",\"body\":{\"allThreadsContinued\":true}}");
        else
            db_puts(&b, ",\"body\":{}}");
        return db_take(&b);
    }

    if (!strcmp(cmd, "stackTrace") || !strcmp(cmd, "scopes") ||
        !strcmp(cmd, "variables")  || !strcmp(cmd, "evaluate")) {
        char *resp = NULL;
        size_t alen = (size_t)(args_e - args_s);

        EnterCriticalSection(&g_dbg_cs);
        if (!g_paused || !g_paused_L) {
            LeaveCriticalSection(&g_dbg_cs);
            return dbg_make_error_resp(req_seq, cmd, "Lua VM is not paused at a breakpoint");
        }
        if (GetCurrentThreadId() == g_paused_tid) {
            resp = dbg_exec_paused_cmd_owner(g_paused_L, g_paused_mod, req_seq, cmd, args_s, args_e);
            LeaveCriticalSection(&g_dbg_cs);
            return resp;
        }
        while (g_req_busy && g_paused && InterlockedCompareExchange(&g_dbg_shutting_down, 0, 0) == 0)
            SleepConditionVariableCS(&g_dbg_cv_req, &g_dbg_cs, 25);
        if (!g_paused || !g_paused_L) {
            LeaveCriticalSection(&g_dbg_cs);
            return dbg_make_error_resp(req_seq, cmd, "Lua VM is no longer paused");
        }
        g_req_busy = 1;
        g_req_done = 0;
        g_req_seq  = req_seq;
        strncpy_s(g_req_cmd, sizeof g_req_cmd, cmd, _TRUNCATE);
        free(g_req_args);
        g_req_args = (char *)malloc(alen + 1);
        if (!g_req_args) {
            g_req_busy = 0;
            WakeAllConditionVariable(&g_dbg_cv_req);
            LeaveCriticalSection(&g_dbg_cs);
            return dbg_make_error_resp(req_seq, cmd, "out of memory");
        }
        memcpy(g_req_args, args_s, alen);
        g_req_args[alen] = 0;
        g_req_args_len = alen;
        g_req_resp     = NULL;
        g_req_pending  = 1;
        WakeAllConditionVariable(&g_dbg_cv_state);

        while (!g_req_done && InterlockedCompareExchange(&g_dbg_shutting_down, 0, 0) == 0)
            SleepConditionVariableCS(&g_dbg_cv_req, &g_dbg_cs, 25);

        resp = g_req_resp;
        g_req_resp = NULL;
        free(g_req_args);
        g_req_args = NULL;
        g_req_args_len = 0;
        g_req_pending = 0;
        g_req_busy = 0;
        WakeAllConditionVariable(&g_dbg_cv_req);
        LeaveCriticalSection(&g_dbg_cs);
        return resp ? resp : dbg_make_error_resp(req_seq, cmd, "inspection interrupted");
    }

    return dbg_make_error_resp(req_seq, cmd, "unknown DAP command");
}

char *sh_script_debug_handle_dap_json(const char *req_json, size_t req_len, char **out_event_json)
{
    int resume_vm = 0;
    char *resp = dbg_handle_dap_json_ex(req_json, req_len, out_event_json, &resume_vm);
    if (resume_vm) dbg_commit_resume();
    return resp;
}

/* ---- overlapped local named-pipe server (\\.\pipe\snapmap-plus-dap.<pid>) ---- */

int sh_script_debug_pipe_name(wchar_t *out, size_t cap)
{
    int n;
    if (!out || cap < 40) return 0;
    n = _snwprintf_s(out, cap, _TRUNCATE, L"\\\\.\\pipe\\snapmap-plus-dap.%lu",
                     (unsigned long)GetCurrentProcessId());
    return n > 0;
}

static HANDLE dbg_create_pipe_instance(void)
{
    wchar_t name[96];
    if (!sh_script_debug_pipe_name(name, sizeof(name) / sizeof(name[0])))
        return INVALID_HANDLE_VALUE;
    return CreateNamedPipeW(
        name,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        2,
        65536,
        65536,
        0,
        NULL);
}

static int pipe_read_chunk(HANDLE hPipe, HANDLE hStop, HANDLE hReadEv, char *dst, DWORD max_bytes, DWORD *out_got)
{
    OVERLAPPED ov;
    HANDLE waits[2];
    DWORD got = 0, w;
    BOOL ok;
    *out_got = 0;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = hReadEv;
    ResetEvent(hReadEv);
    ok = ReadFile(hPipe, dst, max_bytes, &got, &ov);
    if (ok) {
        *out_got = got;
        return got > 0;
    }
    if (GetLastError() != ERROR_IO_PENDING) return 0;
    waits[0] = hStop;
    waits[1] = hReadEv;
    w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    if (w != WAIT_OBJECT_0 + 1) {
        CancelIo(hPipe);
        return 0;
    }
    if (!GetOverlappedResult(hPipe, &ov, &got, FALSE) || got == 0) return 0;
    *out_got = got;
    return 1;
}

static void dbg_serve_pipe_client(HANDLE hPipe, HANDLE hStop)
{
    HANDLE hReadEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    char *rx = NULL;
    size_t rx_len = 0, rx_cap = 8192;
    if (!hReadEv) return;
    rx = (char *)malloc(rx_cap);
    if (!rx) { CloseHandle(hReadEv); return; }

    EnterCriticalSection(&g_pipe_write_cs);
    InterlockedExchange(&g_client_ndjson, 0);
    g_active_client_pipe = hPipe;
    LeaveCriticalSection(&g_pipe_write_cs);

    while (WaitForSingleObject(hStop, 0) != WAIT_OBJECT_0) {
        /* Support both standard DAP "Content-Length: <N>\r\n\r\n<body>" framing and NDJSON "{...}\n". */
        for (;;) {
            size_t lead = 0;
            while (lead < rx_len && (rx[lead] == ' ' || rx[lead] == '\t' || rx[lead] == '\r' || rx[lead] == '\n'))
                lead++;
            if (lead > 0) {
                memmove(rx, rx + lead, rx_len - lead);
                rx_len -= lead;
            }
            if (rx_len == 0) break;

            if (rx[0] == '{') {
                char *nl = (char *)memchr(rx, '\n', rx_len);
                size_t line_len, consume_len;
                char *ev_json = NULL, *resp;
                int resume_vm = 0;
                if (!nl) {
                    if (rx_len > DAP_MAX_FRAME_BYTES) goto client_done;
                    break;
                }
                InterlockedExchange(&g_client_ndjson, 1);
                consume_len = (size_t)(nl - rx) + 1;
                line_len = (size_t)(nl - rx);
                if (line_len > 0 && rx[line_len - 1] == '\r') line_len--;
                resp = dbg_handle_dap_json_ex(rx, line_len, &ev_json, &resume_vm);
                if (resp) { dbg_send_pipe_frame(resp); free(resp); }
                if (ev_json) { dbg_send_pipe_frame(ev_json); free(ev_json); }
                if (resume_vm) dbg_commit_resume();
                memmove(rx, rx + consume_len, rx_len - consume_len);
                rx_len -= consume_len;
                continue;
            }

            {
                char *hdr_end = NULL;
                size_t i, hdr_bytes, body_len = 0;
                const char *cl;
                if (rx_len < 18) break;
                for (i = 0; i + 3 < rx_len; i++) {
                    if (rx[i] == '\r' && rx[i + 1] == '\n' && rx[i + 2] == '\r' && rx[i + 3] == '\n') {
                        hdr_end = rx + i;
                        break;
                    }
                }
                if (!hdr_end) {
                    if (rx_len > 4096) goto client_done; /* malformed header */
                    break;
                }
                InterlockedExchange(&g_client_ndjson, 0);
                hdr_bytes = (size_t)(hdr_end - rx) + 4;
                *hdr_end = 0;
                cl = strstr(rx, "Content-Length:");
                if (!cl) cl = strstr(rx, "content-length:");
                if (!cl) goto client_done;
                body_len = (size_t)strtoul(cl + 15, NULL, 10);
                *hdr_end = '\r';
                if (body_len == 0 || body_len > DAP_MAX_FRAME_BYTES) goto client_done;
                if (rx_len < hdr_bytes + body_len) break;

                {
                    char *ev_json = NULL;
                    int resume_vm = 0;
                    char *resp = dbg_handle_dap_json_ex(rx + hdr_bytes, body_len, &ev_json, &resume_vm);
                    if (resp) {
                        dbg_send_pipe_frame(resp);
                        free(resp);
                    }
                    if (ev_json) {
                        dbg_send_pipe_frame(ev_json);
                        free(ev_json);
                    }
                    /* Wake the paused VM strictly AFTER sending the continue/step response frame! */
                    if (resume_vm) dbg_commit_resume();
                }
                memmove(rx, rx + hdr_bytes + body_len, rx_len - (hdr_bytes + body_len));
                rx_len -= (hdr_bytes + body_len);
            }
        }

        if (rx_len + 4096 > rx_cap) {
            size_t ncap = rx_cap * 2;
            char *p;
            if (ncap > DAP_MAX_FRAME_BYTES + 8192) break;
            p = (char *)realloc(rx, ncap);
            if (!p) break;
            rx = p;
            rx_cap = ncap;
        }
        {
            DWORD got = 0;
            if (!pipe_read_chunk(hPipe, hStop, hReadEv, rx + rx_len, 4096, &got))
                break;
            rx_len += (size_t)got;
        }
    }

client_done:
    EnterCriticalSection(&g_pipe_write_cs);
    if (g_active_client_pipe == hPipe)
        g_active_client_pipe = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_pipe_write_cs);

    /* Ensure disconnecting a pipe client never leaves DOOM paused at a breakpoint! */
    EnterCriticalSection(&g_dbg_cs);
    g_dbg_attached = 0;
    g_step_mode    = SH_DAP_STEP_NONE;
    g_step_L       = NULL;
    memset(g_bp_files, 0, sizeof g_bp_files);
    dbg_rebuild_global_bitset_locked();
    if (g_paused) {
        g_paused = 0;
        WakeAllConditionVariable(&g_dbg_cv_state);
    }
    LeaveCriticalSection(&g_dbg_cs);

    free(rx);
    CloseHandle(hReadEv);
}

static DWORD WINAPI dbg_pipe_worker(LPVOID param)
{
    HANDLE hConnEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    (void)param;
    if (!hConnEv) {
        InterlockedExchange(&g_pipe_listening, 0);
        return 0;
    }

    while (WaitForSingleObject(g_pipe_stop_ev, 0) != WAIT_OBJECT_0) {
        HANDLE hPipe;
        OVERLAPPED ov;
        BOOL connected = FALSE;

        EnterCriticalSection(&g_dbg_cs);
        hPipe = g_pipe_ready_handle;
        g_pipe_ready_handle = INVALID_HANDLE_VALUE;
        LeaveCriticalSection(&g_dbg_cs);

        if (hPipe == INVALID_HANDLE_VALUE)
            hPipe = dbg_create_pipe_instance();
        if (hPipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(g_pipe_stop_ev, 50) == WAIT_OBJECT_0) break;
            continue;
        }

        memset(&ov, 0, sizeof ov);
        ov.hEvent = hConnEv;
        ResetEvent(hConnEv);
        if (ConnectNamedPipe(hPipe, &ov)) {
            connected = TRUE;
        } else {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2];
                DWORD w;
                waits[0] = g_pipe_stop_ev;
                waits[1] = hConnEv;
                w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(hPipe, &ov, &dummy, FALSE);
                } else {
                    CancelIo(hPipe);
                }
            }
        }

        if (connected && WaitForSingleObject(g_pipe_stop_ev, 0) != WAIT_OBJECT_0) {
            if (!sh_script_dev_locked())
                dbg_serve_pipe_client(hPipe, g_pipe_stop_ev);
            DisconnectNamedPipe(hPipe);
        }
        CloseHandle(hPipe);
    }

    CloseHandle(hConnEv);
    InterlockedExchange(&g_pipe_listening, 0);
    return 0;
}

void sh_script_debug_init(void)
{
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    if (!g_dbg_bound) {
        g_dbg_bound = 1;
        shs_debug_bind_runtime(&k_dbg_runtime_ops);
    }
    InterlockedExchange(&g_dbg_shutting_down, 0);
    LeaveCriticalSection(&g_dbg_cs);
}

int sh_script_debug_listen(int enable)
{
    sh_script_debug_init();
    if (!enable) {
        HANDLE hThread = NULL;
        EnterCriticalSection(&g_dbg_cs);
        if (g_pipe_stop_ev) SetEvent(g_pipe_stop_ev);
        if (g_paused) {
            g_paused = 0;
            WakeAllConditionVariable(&g_dbg_cv_state);
        }
        hThread = g_pipe_thread;
        g_pipe_thread = NULL;
        LeaveCriticalSection(&g_dbg_cs);

        if (hThread) {
            WaitForSingleObject(hThread, 3000);
            CloseHandle(hThread);
        }
        EnterCriticalSection(&g_dbg_cs);
        if (g_pipe_ready_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(g_pipe_ready_handle);
            g_pipe_ready_handle = INVALID_HANDLE_VALUE;
        }
        if (g_pipe_stop_ev) {
            CloseHandle(g_pipe_stop_ev);
            g_pipe_stop_ev = NULL;
        }
        InterlockedExchange(&g_pipe_listening, 0);
        LeaveCriticalSection(&g_dbg_cs);
        return 1;
    }

    if (sh_script_dev_locked()) return 0;

    EnterCriticalSection(&g_dbg_cs);
    if (g_pipe_thread != NULL && InterlockedCompareExchange(&g_pipe_listening, 0, 0) != 0) {
        LeaveCriticalSection(&g_dbg_cs);
        return 1;
    }
    if (!g_pipe_stop_ev)
        g_pipe_stop_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    else
        ResetEvent(g_pipe_stop_ev);
    if (!g_pipe_stop_ev) {
        LeaveCriticalSection(&g_dbg_cs);
        return 0;
    }
    /* Create the first pipe instance synchronously so callers connecting right after
     * sh_script_debug_listen(1) returns never race worker-thread startup. */
    g_pipe_ready_handle = dbg_create_pipe_instance();
    if (g_pipe_ready_handle == INVALID_HANDLE_VALUE) {
        CloseHandle(g_pipe_stop_ev);
        g_pipe_stop_ev = NULL;
        LeaveCriticalSection(&g_dbg_cs);
        return 0;
    }
    InterlockedExchange(&g_pipe_listening, 1);
    g_pipe_thread = CreateThread(NULL, 0, dbg_pipe_worker, NULL, 0, NULL);
    if (!g_pipe_thread) {
        InterlockedExchange(&g_pipe_listening, 0);
        CloseHandle(g_pipe_ready_handle);
        g_pipe_ready_handle = INVALID_HANDLE_VALUE;
        CloseHandle(g_pipe_stop_ev);
        g_pipe_stop_ev = NULL;
        LeaveCriticalSection(&g_dbg_cs);
        return 0;
    }
    LeaveCriticalSection(&g_dbg_cs);
    return 1;
}

int sh_script_debug_is_listening(void)
{
    return InterlockedCompareExchange(&g_pipe_listening, 0, 0) != 0;
}

int sh_script_debug_is_attached(void)
{
    int a;
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    a = g_dbg_attached;
    LeaveCriticalSection(&g_dbg_cs);
    return a;
}

int sh_script_debug_is_paused(void)
{
    int p;
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    p = g_paused;
    LeaveCriticalSection(&g_dbg_cs);
    return p;
}

void sh_script_debug_shutdown(void)
{
    dbg_ensure_locks();
    InterlockedExchange(&g_dbg_shutting_down, 1);
    (void)sh_script_debug_listen(0);
    EnterCriticalSection(&g_dbg_cs);
    g_dbg_attached            = 0;
    g_step_mode               = SH_DAP_STEP_NONE;
    g_step_L                  = NULL;
    g_sim_pause_ticks         = 0;
    g_last_compensated_ticks  = 0;
    memset(g_bp_files, 0, sizeof g_bp_files);
    dbg_rebuild_global_bitset_locked();
    if (g_paused) {
        g_paused = 0;
        WakeAllConditionVariable(&g_dbg_cv_state);
    }
    LeaveCriticalSection(&g_dbg_cs);
    InterlockedExchange(&g_stat_fast_skips, 0);
    InterlockedExchange(&g_stat_getinfo_calls, 0);
    InterlockedExchange(&g_dbg_shutting_down, 0);
    if (sh_script_on_owner_thread())
        shs_for_each_mod(dbg_sync_each_cb, NULL);
}

/* ---- diagnostic & console helpers ---- */

typedef struct mask_query {
    const char *salt;
    int         mask;
} mask_query;

static void dbg_mask_cb(shs_mod *m, void *ctx)
{
    mask_query *q = (mask_query *)ctx;
    if (!m || !m->L || !q->salt) return;
    if (_stricmp(m->salt, q->salt) == 0)
        q->mask = lua_gethookmask(m->L);
}

int sh_script_debug_mod_hook_mask(const char *salt)
{
    mask_query q;
    q.salt = salt;
    q.mask = -1;
    if (!salt || !sh_script_on_owner_thread()) return -1;
    shs_for_each_mod(dbg_mask_cb, &q);
    return q.mask;
}

void sh_script_debug_test_simulate_pause_ms(unsigned extra_ms)
{
    dbg_ensure_locks();
    EnterCriticalSection(&g_dbg_cs);
    g_sim_pause_ticks += ((long long)extra_ms * g_qpf) / 1000LL;
    LeaveCriticalSection(&g_dbg_cs);
}

void sh_script_debug_get_stats(unsigned long *out_fast_skips,
                               unsigned long *out_getinfo_calls,
                               long long *out_last_compensated_ticks)
{
    dbg_ensure_locks();
    if (out_fast_skips)
        *out_fast_skips = (unsigned long)InterlockedCompareExchange(&g_stat_fast_skips, 0, 0);
    if (out_getinfo_calls)
        *out_getinfo_calls = (unsigned long)InterlockedCompareExchange(&g_stat_getinfo_calls, 0, 0);
    if (out_last_compensated_ticks) {
        EnterCriticalSection(&g_dbg_cs);
        *out_last_compensated_ticks = g_last_compensated_ticks;
        LeaveCriticalSection(&g_dbg_cs);
    }
}

static void dbg_say(sh_script_debug_line_fn line, void *ctx, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!line) return;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    line(ctx, buf);
}

void sh_script_debug_console(int argc, const char *const *argv,
                             sh_script_debug_line_fn line, void *context)
{
    char pipe_ascii[128];
    wchar_t pipe_w[96];
    pipe_ascii[0] = 0;
    if (sh_script_debug_pipe_name(pipe_w, sizeof(pipe_w) / sizeof(pipe_w[0]))) {
        size_t conv = 0;
        wcstombs_s(&conv, pipe_ascii, sizeof pipe_ascii, pipe_w, _TRUNCATE);
    }

    if (argc > 0 && argv && argv[0] && !_stricmp(argv[0], "wire")) {
        char *json = sh_script_debug_net_wire_stats_json();
        dbg_say(line, context, "0x32 co-op wire stats: %s", json ? json : "{}");
        free(json);
        return;
    }
    if (argc > 0 && argv && argv[0] && (!_stricmp(argv[0], "on") || !_stricmp(argv[0], "listen"))) {
        if (sh_script_dev_locked()) {
            dbg_say(line, context,
                    "Lua DAP debugger is refused in client realm or multi-peer sessions.");
            return;
        }
        if (!sh_script_debug_listen(1)) {
            dbg_say(line, context, "Lua DAP pipe listener could not be opened.");
            return;
        }
        dbg_say(line, context, "Lua DAP debugger listening on %s (0 overhead while detached).", pipe_ascii);
        return;
    }
    if (argc > 0 && argv && argv[0] && !_stricmp(argv[0], "off")) {
        sh_script_debug_clear_all_breakpoints();
        (void)sh_script_debug_listen(0);
        dbg_say(line, context, "Lua DAP debugger stopped and all breakpoints cleared.");
        return;
    }
    dbg_say(line, context,
            "Lua DAP debugger: %s on %s (attached=%d, breakpoints=%d, dev_locked=%d). "
            "Use 'sh_scripts debug on|off|wire'.",
            sh_script_debug_is_listening() ? "listening" : "off",
            pipe_ascii,
            sh_script_debug_is_attached(),
            sh_script_debug_breakpoint_count(),
            sh_script_dev_locked());
}
