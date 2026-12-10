/* script_runtime.c -- see script_runtime.h. Every Lua call runs inside lua_pcall as a C job (one event, think,
 * removal, timer batch, file or handler list) that calls the handlers with lua_call, so an allocation failure
 * while building arguments is a protected error and Lua's panic is never reached. A stopped or ended mod's state
 * is closed at the top of the tick, map start or map end, never from inside a call into Lua. */
#include "../../common/text.h"
#include "script_internal.h"
#include "script_fsm.h"
#include "script_reason.h"
#include "script_compile.h"
#include "script_hooks.h"
#include "../modauthor.h"   /* SH_MA_SOUND_NAME: a mod sound's engine name */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#ifdef SH_DIAG
#include "../diag_status.h"
#endif
#endif

/* ------------------------------------------------------------------ state */

static shs_mod **g_modv;                     /* every mod seen this session, each kept in place */
static int       g_nmods, g_cmods;
static SRWLOCK   g_lock = SRWLOCK_INIT;      /* status, queues, bindings, owners, logs */
static SRWLOCK   g_run = SRWLOCK_INIT;       /* one caller runs Lua at a time */
static volatile DWORD g_run_tid;
static volatile LONG  g_script_tid;          /* main thread owning the active Play script session, 0 when inactive */
static int (*g_event_unhook)(lua_State *L, int idx);
static int       g_end_pending;
static int       g_end_handlers;             /* the deferred map end runs end handlers */
static int       g_active;
static int       g_started;                  /* the prepared mods have had their first tick */
static volatile LONG g_realm = SH_API_REALM_SERVER; /* active execution realm (server or client) */
static volatile LONG g_enemy_bindings;
static char *(*g_enemy_behavior)(const char *, const char *);
static void (*g_scan_entities)(void);
static double    g_now, g_dt;
static const sh_script_source *g_source;

static sh_script_map_mods_fn g_provider;
static void     *g_provider_ctx;
static sh_script_line_fn g_console;
static void     *g_console_ctx;

static const sh_script_limits k_limits = { SH_SCRIPT_WALL_MS };
static sh_script_limits g_limits = { SH_SCRIPT_WALL_MS };

static sh_script_api_row *g_api;             /* the API table's rows as modules added them; grows */
static int g_napi, g_capi;
static const sh_script_api_row **g_api_tables;   /* the row tables added, so one is added once */
static int g_napi_tables, g_capi_tables;
static int (*g_kind_of)(uint64_t handle);
static const char *(*g_class_of)(uint64_t handle);

static long long g_qpf;

const sh_script_limits *shs_limits(void) { return &g_limits; }
double shs_now(void) { return g_now; }

void sh_script_set_realm(int realm)
{
    int r = (realm == SH_API_REALM_CLIENT) ? SH_API_REALM_CLIENT : SH_API_REALM_SERVER;
    InterlockedExchange(&g_realm, (LONG)r);
}

int sh_script_realm(void)
{
    return (int)InterlockedCompareExchange(&g_realm, 0, 0);
}

void sh_script_limits_set(const sh_script_limits *limits) { if (limits) g_limits = *limits; }
void sh_script_limits_reset(void) { g_limits = k_limits; }

static long long qpc(void)
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

static void lower(char *s)
{
    for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}

static void copyz(char *out, size_t cap, const char *s)
{
    size_t n;
    if (!cap) return;
    if (!s) s = "";
    n = strlen(s);
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

shs_mod *shs_mod_of(lua_State *L)
{
    return *(shs_mod **)lua_getextraspace(L);
}

const char *sh_script_salt(lua_State *L) { shs_mod *m = L ? shs_mod_of(L) : NULL; return m ? m->salt : ""; }
const char *sh_script_mod_name(lua_State *L) { shs_mod *m = L ? shs_mod_of(L) : NULL; return m ? m->name : ""; }

/* -------------------------------------------------------------------- log */

/* Free every kept line. Lock held. */
static void log_free(shs_mod *m)
{
    int i;
    for (i = 0; i < m->nlog; i++) free(m->log[i]);
    free(m->log);
    m->log = NULL;
    m->nlog = m->clog = 0;
}

/* The log keeps every line of the map, whole; the window may show a tail. */
void shs_log(shs_mod *m, const char *line)
{
    char *kept, *console;
    size_t n = strlen(line), cn;
    int is_stop = strncmp(line, "Script stopped:", 15) == 0;
    kept = (char *)malloc(n + 1);
    if (kept) memcpy(kept, line, n + 1);
    AcquireSRWLockExclusive(&g_lock);
    if (kept && m->nlog == m->clog) {
        int cap = m->clog ? m->clog * 2 : 64;
        char **grown = (char **)realloc(m->log, (size_t)cap * sizeof *grown);
        if (grown) { m->log = grown; m->clog = cap; }
    }
    if (kept && m->nlog < m->clog) { m->log[m->nlog++] = kept; kept = NULL; }
    if (is_stop) {
        char *copy = _strdup(line);
        if (copy) { free(m->stop_line); m->stop_line = copy; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    free(kept);                                   /* only when memory had no room to keep it */
    cn = n + strlen(m->name) + 16;
    console = (char *)malloc(cn);
    if (!console) return;
    if (is_stop) memcpy(console, line, n + 1);
    else sprintf_s(console, cn, "Script (%s): %s", m->name, line);
#ifndef SH_SCRIPT_PURE
    backend_log(console);
#endif
    if (g_console) g_console(g_console_ctx, console);
    free(console);
}

void sh_script_set_console(sh_script_line_fn fn, void *context)
{
    g_console = fn;
    g_console_ctx = context;
}

void sh_script_set_map_provider(sh_script_map_mods_fn fn, void *context)
{
    g_provider = fn;
    g_provider_ctx = context;
}

/* ----------------------------------------------------------- allocation */

/* Per-mod Lua memory cap (64 MiB). Returning NULL lets Lua run emergency GC before raising LUA_ERRMEM. */
#define SHS_MEM_LIMIT ((size_t)64u << 20)

/* Counts every byte (sh_script_bytes_in_use) and enforces SHS_MEM_LIMIT per mod. Lua never asks a shrink to fail. */
static void *shs_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    shs_mod *m = (shs_mod *)ud;
    size_t old = ptr ? osize : 0;
    void *p;
    if (nsize == 0) {
        if (ptr) { m->mem -= old; free(ptr); }
        return NULL;
    }
    if (nsize > old) {
        size_t delta = nsize - old;
        if (delta > SHS_MEM_LIMIT || m->mem > SHS_MEM_LIMIT - delta) return NULL;
    }
    p = realloc(ptr, nsize);
    if (!p) return (nsize <= old) ? ptr : NULL;
    m->mem = m->mem - old + nsize;
    return p;
}

/* ------------------------------------------------------------- bounds */

/* luaL_where with the script's file whole ("" for a line that is not a script's). */
static void push_where(lua_State *L, int level)
{
    char *file = NULL;
    int line = 0;
    sh_script_where_line(L, level, &file, &line);
    if (file) lua_pushfstring(L, "%s:%d: ", file, line);
    else lua_pushliteral(L, "");
    free(file);
}

int shs_raise_stop(lua_State *L, int level)
{
    push_where(L, level);
    lua_pushstring(L, "stopped");
    lua_concat(L, 2);
    return lua_error(L);
}

int shs_stop_unknown_call(lua_State *L, int stop, const char *name, int level)
{
    shs_mod *m = shs_mod_of(L);
    if (m->stop < 0) {
        m->stop = stop;
        copyz(m->stop_call, sizeof m->stop_call, name && name[0] ? name : "?");
    }
    return shs_raise_stop(L, level);
}

/* _G's __index: an unset global is nil as in Lua, and is remembered with where it was read so a pcall can name it. */
static int global_missing(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    lua_Debug ar;
    const char *key = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : NULL;
    if (key && lua_getstack(L, 1, &ar) && lua_getinfo(L, "Sl", &ar)) {
        copyz(m->miss_name, sizeof m->miss_name, key);
        m->miss_src = ar.source;
        m->miss_line = ar.currentline;
    }
    lua_pushnil(L);
    return 1;
}

const char *shs_missing_global_here(lua_State *L, int level)
{
    shs_mod *m = shs_mod_of(L);
    lua_Debug ar;
    if (!m->miss_name[0] || !lua_getstack(L, level, &ar) || !lua_getinfo(L, "Sl", &ar)) return NULL;
    if (ar.source != m->miss_src || ar.currentline != m->miss_line) return NULL;
    return m->miss_name;
}

/* The one protection against a script that never returns: a delivery (handler call, timer or coroutine resume)
 * that has run longer than the wall-clock stop is stopped. */
static int over_bound(shs_mod *m)
{
    if (m->stop >= 0) return 1;
    if (g_limits.wall_ms && (qpc() - m->wall_start) * 1000 / g_qpf > (long long)g_limits.wall_ms)
        m->stop = SH_SCRIPT_STOP_WALL;
    return m->stop >= 0;
}

void shs_check_clock(lua_State *L)
{
    if (over_bound(shs_mod_of(L))) shs_raise_stop(L, 1);
}

/* A pattern match checks the clock every 1024 of its steps (one pattern can
 * run long inside a single VM instruction). */
void shs_match_step(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    if ((++m->pattern_steps & 1023) == 0) over_bound(m);
    if (m->stop >= 0) shs_raise_stop(L, 1);
}

/* A function's file as the product named its chunk ("=scripts\x.lua"), whole: Lua's short_src is cut to
 * LUA_IDSIZE. */
static const char *src_name(const lua_Debug *ar)
{
    return ar->source && ar->source[0] == '=' ? ar->source + 1 : ar->short_src;
}

/* The count hook, run every SH_SCRIPT_HOOK_STRIDE instructions in every coroutine of the state: it notes the
 * running script line and checks the wall clock. */
static void shs_hook(lua_State *L, lua_Debug *ar)
{
    shs_mod *m = shs_mod_of(L);
    if (m->stop < 0 && lua_getinfo(L, "Sl", ar)) {
        const char *src = src_name(ar);
        if (!m->last_src || strcmp(m->last_src, src)) {
            free(m->last_src);
            m->last_src = _strdup(src);
        }
        m->last_line = ar->currentline;
    }
    if (over_bound(m)) shs_raise_stop(L, 0);
}

void shs_call_reset(shs_mod *m)
{
    if (m->charging > 1) return;
    m->pattern_steps = 0;
    m->wall_start = qpc();
    free(m->last_src);
    m->last_src = NULL;
    m->last_line = 0;
}

static void call_begin(shs_mod *m)
{
    if (m->charging == 0) shs_call_reset(m);
    m->charging++;
}

/* ---------------------------------------------------------- delivery */

static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

/* Where the error was raised: the message's own "scripts\x.lua:N:" prefix,
 * else the innermost script line on the stack. */
void shs_where_from(shs_mod *m, lua_State *L, int first)
{
    lua_Debug ar;
    int level;
    if (m->err_file) return;
    for (level = first; lua_getstack(L, level, &ar); level++) {
        if (!lua_getinfo(L, "Sl", &ar)) break;
        if (ar.currentline > 0 && starts(src_name(&ar), "scripts\\")) {
            m->err_file = _strdup(src_name(&ar));
            m->err_line = ar.currentline;
            return;
        }
    }
}

static int shs_msgh(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    const char *msg = lua_isstring(L, 1) ? lua_tostring(L, 1) : NULL;
    if (!m->err_file) {
        shs_where_msg(m, msg);
        if (!m->err_file) shs_where_from(m, L, 1);
    }
    lua_settop(L, 1);
    return 1;
}

static void close_mod(shs_mod *m, int status);

static void stop_line(shs_mod *m, const char *file, int line, const char *what, const char *todo)
{
    char *disp = _strdup(file ? file : ""), *text;
    size_t i;
    if (!disp) return;
    for (i = 0; disp[i]; i++) if (disp[i] == '/') disp[i] = '\\';
    text = sh_script_stop_text(m->name, disp, line, what ? what : "stopped", todo);   /* the line whole */
    free(disp);
    if (!text) return;
    shs_log(m, text);
    free(text);
}

/* Lua cuts a chunk name in messages to LUA_IDSIZE - 1 bytes (luaO_chunkid), so a message's file is taken only
 * when shorter than that (hence whole); else the stack says where. */
static char *msg_file(const char *msg, int *line, const char **rest)
{
    char *file = NULL;
    const char *r = sh_script_split_where(msg, &file, line);
    if (rest) *rest = r;
    if (file && strlen(file) >= LUA_IDSIZE - 1) { free(file); file = NULL; *line = 0; }
    return file;
}

void sh_script_where_line(lua_State *L, int level, char **file, int *line)
{
    lua_Debug ar;
    *file = NULL;
    *line = 0;
    if (lua_getstack(L, level, &ar) && lua_getinfo(L, "Sl", &ar) && ar.currentline > 0 &&
        starts(src_name(&ar), "scripts\\")) {
        *file = _strdup(src_name(&ar));
        *line = ar.currentline;
    }
}

void shs_where_msg(shs_mod *m, const char *msg)
{
    int line = 0;
    char *file;
    if (m->err_file || !msg) return;
    file = msg_file(msg, &line, NULL);
    if (file) { m->err_file = file; m->err_line = line; }
}

/* Word and log the stop of a failed call; the error object is on L's top. */
static void stop_from_error(shs_mod *m, lua_State *L, int status)
{
    char *todo = NULL, *file = NULL, *what = NULL;
    int line = 0;
    const char *msg = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
    if (status == LUA_ERRMEM && m->stop < 0) m->stop = SH_SCRIPT_STOP_MEMORY;
    if (m->stop >= 0) {
        sh_script_reason_stop(m->stop, (unsigned long long)g_limits.wall_ms, m->stop_call, &what, &todo);
        if (m->err_file) { file = _strdup(m->err_file); line = m->err_line; }
        else if (msg) file = msg_file(msg, &line, NULL);
        if (!file && m->last_src) { file = _strdup(m->last_src); line = m->last_line; }
    } else if (msg) {
        const char *text = msg;
        file = msg_file(msg, &line, &text);
        if (m->err_file) { free(file); file = _strdup(m->err_file); line = m->err_line; }
        sh_script_reason(text, &what, &todo);
    } else {
        file = m->err_file ? _strdup(m->err_file) : NULL;
        line = m->err_line;
        what = _strdup("the script raised an error whose value is not text");
        todo = _strdup("Give error(...) a text that says what went wrong");
    }
    stop_line(m, file, line, what, todo);
    free(what);
    free(todo);
    free(file);
}

/* Run the C job `job` with `ud` as one protected call. 1 when it returned,
 * 0 when the mod stopped (its state is closed). */
static int run_job(shs_mod *m, lua_CFunction job, void *ud)
{
    lua_State *L = m->L;
    int base, status;
    if (!L || m->status != SH_SCRIPT_RUNNING) return 0;
    base = lua_gettop(L);
    lua_pushcfunction(L, shs_msgh);
    lua_pushcfunction(L, job);
    lua_pushlightuserdata(L, ud);
    free(m->err_file);
    m->err_file = NULL;
    m->err_line = 0;
    call_begin(m);
    status = lua_pcall(L, 1, 0, base + 1);
    if (m->charging > 0) m->charging--;
    if (status == LUA_OK && m->stop < 0) {
        lua_settop(L, base);
        return 1;
    }
    if (status == LUA_OK) lua_pushnil(L);
    stop_from_error(m, L, status == LUA_OK ? LUA_ERRRUN : status);
    close_mod(m, SH_SCRIPT_STOPPED);
    return 0;
}

/* Call the function below nargs arguments, as one handler of a job. */
static void call_handler(lua_State *L, int nargs)
{
    shs_call_reset(shs_mod_of(L));
    lua_call(L, nargs, 0);
}

/* Push H[kind][key] (a list or nil). */
static int push_handlers(lua_State *L, const char *kind, const char *key)
{
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HANDLERS);
    lua_getfield(L, -1, kind);
    lua_remove(L, -2);
    if (!key) return lua_type(L, -1) == LUA_TTABLE;
    if (lua_type(L, -1) != LUA_TTABLE) return 0;
    lua_getfield(L, -1, key);
    lua_remove(L, -2);
    return lua_type(L, -1) == LUA_TTABLE;
}

/* Call each function of the list at `list` with the `nargs` values at
 * args..args+nargs-1. */
static void call_list(lua_State *L, int list, int args, int nargs)
{
    lua_Integer i;
    for (i = 1;; i++) {
        int k;
        if (lua_rawgeti(L, list, i) != LUA_TFUNCTION) { lua_pop(L, 1); break; }
        for (k = 0; k < nargs; k++) lua_pushvalue(L, args + k);
        call_handler(L, nargs);
    }
}

/* ------------------------------------------------------------ entities */

/* kind: the handle's kind as SH_API_KIND_* + 1 once the game has said it, 0 until then. */
typedef struct shs_entity_ud { uint64_t handle; int dead; int kind; } shs_entity_ud;

void sh_script_push_entity(lua_State *L, uint64_t handle)
{
    shs_entity_ud *e;
    if (!handle) { lua_pushnil(L); return; }
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_ENTS);
    if (lua_rawgeti(L, -1, (lua_Integer)handle) == LUA_TUSERDATA) { lua_remove(L, -2); return; }
    lua_pop(L, 1);
    e = (shs_entity_ud *)lua_newuserdatauv(L, sizeof *e, 1);
    e->handle = handle;
    e->dead = 0;
    e->kind = 0;
    lua_newtable(L);
    lua_setiuservalue(L, -2, 1);
    luaL_setmetatable(L, SHS_MT_ENTITY);
    lua_pushvalue(L, -1);
    lua_rawseti(L, -3, (lua_Integer)handle);
    lua_remove(L, -2);
}

uint64_t sh_script_check_entity(lua_State *L, int arg, const char *call)
{
    shs_entity_ud *e = (shs_entity_ud *)luaL_testudata(L, arg, SHS_MT_ENTITY);
    if (!e) {
        sh_script_refuse(L, "\"%s\" needs an entity here, got %s", call ? call : "this call",
                         lua_isnoneornil(L, arg) ? "nothing" : luaL_typename(L, arg));
    }
    return e->dead ? 0 : e->handle;
}

static void mark_dead(lua_State *L, uint64_t handle)
{
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_ENTS);
    if (lua_rawgeti(L, -1, (lua_Integer)handle) == LUA_TUSERDATA) {
        shs_entity_ud *e = (shs_entity_ud *)lua_touserdata(L, -1);
        e->dead = 1;
    }
    lua_pop(L, 2);
}

void sh_script_set_kind_ops(int (*kind_of)(uint64_t handle), const char *(*class_of)(uint64_t handle))
{
    g_kind_of = kind_of;
    g_class_of = class_of;
}

/* The slot of a kind's method table in the list ent_index closes over; the last is the untyped handle's. */
#define SHS_KIND_SLOT(kind) ((lua_Integer)(kind) + 1)
#define SHS_UNTYPED_SLOT    SHS_KIND_SLOT(SH_API_KIND_COUNT)

/* The slot of an entity object's method table: its handle's kind, asked of the game until it answers and kept
 * from then on, else the untyped one. */
static lua_Integer ent_slot(shs_entity_ud *e)
{
    if (!e->kind && !e->dead && g_kind_of) {
        int kind = g_kind_of(e->handle);
        if (kind >= 0 && kind < SH_API_KIND_COUNT) e->kind = kind + 1;
    }
    return e->kind ? e->kind : SHS_UNTYPED_SLOT;
}

/* An entity's method, from the table of its handle's kind (upvalue 1: one table per kind, each holding the kind's
 * own methods, its ancestors', and a refusal for every method only other kinds have). */
static int ent_index(lua_State *L)
{
    shs_entity_ud *e = (shs_entity_ud *)lua_touserdata(L, 1);
    const char *key = lua_tostring(L, 2);
    if (key && strcmp(key, "state") == 0) {
        lua_getiuservalue(L, 1, 1);
        return 1;
    }
    lua_rawgeti(L, lua_upvalueindex(1), ent_slot(e));
    lua_pushvalue(L, 2);
    if (lua_rawget(L, -2) == LUA_TNIL)   /* the API guard: an entity has no method of that name */
        return shs_stop_unknown_call(L, SH_SCRIPT_STOP_UNKNOWN_METHOD, key ? key : luaL_typename(L, 2), 1);
    return 1;
}

static int realm_refuse_client(lua_State *L);

/* A method called on a handle of a kind that does not have it (upvalues: the method's name, the kinds that do,
 * the list of method tables). A script may have read the function from one entity and called it on another whose
 * kind has the method: that entity's own function then runs in this call's place. */
static int ent_wrong_kind(lua_State *L)
{
    const char *name = lua_tostring(L, lua_upvalueindex(1));
    shs_entity_ud *e = (shs_entity_ud *)luaL_testudata(L, 1, SHS_MT_ENTITY);
    lua_CFunction own;
    const char *cls;
    if (!e) sh_script_check_entity(L, 1, name);
    lua_rawgeti(L, lua_upvalueindex(3), ent_slot(e));
    lua_getfield(L, -1, name);
    own = lua_tocfunction(L, -1);
    lua_pop(L, 2);
    if (own && own != ent_wrong_kind) {
        if (own == realm_refuse_client)
            return sh_script_refuse(L, "\"%s\" runs on the host; this peer is a client", name);
        return own(L);
    }
    cls = !e->dead && g_class_of ? g_class_of(e->handle) : NULL;
    if (!cls || !cls[0]) cls = SH_API_KINDS[e->kind ? e->kind - 1 : SH_API_KIND_ENTITY].engine_class;
    return sh_script_refuse(L, "\"%s\" is %s call; this is %s %s", name, lua_tostring(L, lua_upvalueindex(2)),
                            strchr("aeiouAEIOU", cls[0]) ? "an" : "a", cls);
}

static int ent_newindex(lua_State *L)
{
    const char *key = lua_tostring(L, 2);
    return sh_script_refuse(L, "an entity's \"%s\" cannot be set; keep your own values in its state table, as e.state.%s",
                            key ? key : "?", key ? key : "value");
}

static int ent_tostring(lua_State *L)
{
    shs_entity_ud *e = (shs_entity_ud *)lua_touserdata(L, 1);
    lua_pushstring(L, e->dead ? "entity (removed)" : "entity");
    return 1;
}

static volatile LONG g_hit_subscribers;
static volatile LONG g_wound_subscribers;
static int (*g_enable_wound_observer)(void);

void sh_script_set_wound_observer(int (*enable)(void)) { g_enable_wound_observer = enable; }

/* The runtime mod whose hooks slot is `hook`, any status. */
static shs_mod *mod_by_hook(int hook)
{
    int i;
    if (hook < 0) return NULL;
    for (i = 0; i < g_nmods; i++) if ((*g_modv[i]).in_map && (*g_modv[i]).hook == hook) return &(*g_modv[i]);
    return NULL;
}

static int subscribed_recipient(uint32_t spawn_id, sh_script_handle *entity, unsigned kind, volatile LONG *subscribers)
{
    int slot = -1;
    shs_mod *m;
    sh_script_handle h;
    *entity = 0;
    if (!InterlockedCompareExchange(subscribers, 0, 0)) return -1;
    h = sh_script_handles_find(spawn_id, &slot);
    if (!h || slot < 0) return -1;
    AcquireSRWLockShared(&g_lock);
    m = mod_by_hook(slot);
    if (m && (m->routed_events & kind) && m->status == SH_SCRIPT_RUNNING) *entity = h;
    ReleaseSRWLockShared(&g_lock);
    return *entity ? slot : -1;
}

int sh_script_hit_recipient(uint32_t spawn_id, sh_script_handle *attacker)
{
    return subscribed_recipient(spawn_id, attacker, SH_SCRIPT_BIND_HIT, &g_hit_subscribers);
}

int sh_script_wound_recipient(uint32_t spawn_id, sh_script_handle *owner)
{
    return subscribed_recipient(spawn_id, owner, SH_SCRIPT_BIND_WOUND, &g_wound_subscribers);
}

/* Ownership is the handle table's: an entity recorded under the mod's slot
 * (placed from its entityDefs or spawned by its scripts) and not removed. */
int sh_script_entity_owner(uint64_t handle, char *salt_out, size_t cap)
{
    int hook, ok = 0;
    shs_mod *m;
    if (!handle || handle > 0xFFFFFFFFull) return 0;
    hook = sh_script_handle_mod((sh_script_handle)handle);
    if (hook < 0 || !sh_script_handle_known((sh_script_handle)handle)) return 0;
    AcquireSRWLockShared(&g_lock);
    m = mod_by_hook(hook);
    if (m && m->status == SH_SCRIPT_RUNNING) {
        copyz(salt_out, cap, m->salt);
        ok = 1;
    }
    ReleaseSRWLockShared(&g_lock);
    return ok;
}

int sh_script_owns_entity(lua_State *L, uint64_t handle)
{
    shs_mod *m = shs_mod_of(L);
    if (!handle || handle > 0xFFFFFFFFull || m->hook < 0) return 0;
    return sh_script_handle_mod((sh_script_handle)handle) == m->hook &&
           sh_script_handle_known((sh_script_handle)handle);
}

/* -------------------------------------------------------------- naming */

int sh_script_refuse(lua_State *L, const char *fmt, ...)
{
    char *text;
    va_list ap;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    push_where(L, 1);
    lua_pushstring(L, text ? text : "out of memory");
    free(text);
    lua_concat(L, 2);
    return lua_error(L);
}

/* Keep the string on top of the stack alive in one of the state's eight name slots and pop it, so the stack is
 * as the call found it. */
static const char *anchor_name(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    const char *p = lua_tostring(L, -1);
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_NAMES) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_createtable(L, SHS_NAME_SLOTS, 0);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_NAMES);
    }
    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, (lua_Integer)(m->name_slot++ % SHS_NAME_SLOTS) + 1);
    lua_pop(L, 2);
    return p;
}

static const char *check_name(lua_State *L, int arg, const char *call, int allow_game, int *is_game, int sound)
{
    shs_mod *m = shs_mod_of(L);
    const char *name, *buf;
    luaL_Buffer b;
    size_t n, i, sl;
    if (is_game) *is_game = 0;
    if (luaL_testudata(L, arg, SHS_MT_GAME)) {
        lua_getiuservalue(L, arg, 1);
        name = lua_tostring(L, -1);
        if (!allow_game)
            sh_script_refuse(L, "\"%s\" can only use this mod's own content, not the game's \"%s\"", call, name ? name : "");
        if (!name) { lua_pop(L, 1); lua_pushstring(L, ""); }
        if (is_game) *is_game = 1;
        return anchor_name(L);
    }
    if (lua_type(L, arg) != LUA_TSTRING)
        sh_script_refuse(L, "\"%s\" needs a name here, got %s", call,
                         lua_isnoneornil(L, arg) ? "nothing" : luaL_typename(L, arg));
    name = lua_tolstring(L, arg, &n);
    if (n == 0) sh_script_refuse(L, "\"%s\" was given a name that is empty", call);
    luaL_buffinit(L, &b);
    for (i = 0; i < n; i++) {
        char c = name[i];
        if (c == '\\') c = '/';
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '/'))
            sh_script_refuse(L, "\"%s\" was given \"%s\", which is not a usable name (use letters, digits, _ - . and /)", call, name);
        luaL_addchar(&b, c);
    }
    luaL_pushresult(&b);
    buf = lua_tostring(L, -1);
    if (buf[0] == '/' || buf[n - 1] == '/' || strstr(buf, "//") || strstr(buf, ".."))
        sh_script_refuse(L, "\"%s\" was given \"%s\", which is not a usable name", call, name);
    sl = strlen(m->salt);
    if (strncmp(buf, "mods/", 5) == 0) {
        if (strncmp(buf + 5, m->salt, sl) != 0 || buf[5 + sl] != '/' || !buf[6 + sl])
            sh_script_refuse(L, "\"%s\" can only use this mod's own content; \"%s\" belongs to another mod", call, name);
        return anchor_name(L);                         /* already the full name */
    }
    if (sound) lua_pushfstring(L, SH_MA_SOUND_NAME, m->salt, buf, m->salt);   /* its last part ends in the namespace */
    else lua_pushfstring(L, "mods/%s/%s", m->salt, buf);
    lua_remove(L, -2);
    return anchor_name(L);
}

const char *sh_script_check_name(lua_State *L, int arg, const char *call, int allow_game, int *is_game)
{
    return check_name(L, arg, call, allow_game, is_game, 0);
}

const char *sh_script_check_sound_name(lua_State *L, int arg, const char *call, int allow_game, int *is_game)
{
    return check_name(L, arg, call, allow_game, is_game, 1);
}

/* --------------------------------------------------------- registration */

/* The handlers a script registers per entityDef are the API table's hook rows on the entity bus
 * (SH_API_ENTITY_HOOKS); each binds what the engine side routes for it. */
static const unsigned k_bits[SH_API_EHOOK_COUNT] = {
    [SH_API_EHOOK_SPAWN] = SH_SCRIPT_BIND_SPAWN,           [SH_API_EHOOK_THINK] = SH_SCRIPT_BIND_THINK,
    [SH_API_EHOOK_REMOVE] = SH_SCRIPT_BIND_REMOVE,         [SH_API_EHOOK_DAMAGE] = SH_SCRIPT_BIND_DAMAGE,
    [SH_API_EHOOK_DEATH] = SH_SCRIPT_BIND_DEATH,           [SH_API_EHOOK_ANIMATION] = SH_SCRIPT_BIND_ANIM,
    [SH_API_EHOOK_PAIN] = SH_SCRIPT_BIND_PAIN,             [SH_API_EHOOK_PROJECTILE] = SH_SCRIPT_BIND_PROJECTILE,
    [SH_API_EHOOK_FRAME_EVENT] = SH_SCRIPT_BIND_FRAME,     [SH_API_EHOOK_HIT] = SH_SCRIPT_BIND_HIT,
    [SH_API_EHOOK_WOUND] = SH_SCRIPT_BIND_WOUND,
};
#define SHS_KINDS      ((int)SH_API_EHOOK_COUNT)
#define SHS_KIND_ANIM  SH_API_EHOOK_ANIMATION
#define SHS_KIND_FRAME SH_API_EHOOK_FRAME_EVENT
/* The kinds whose second value names what in the animation they wait for. */
#define SHS_KEYED(kind) ((kind) == SHS_KIND_ANIM || (kind) == SHS_KIND_FRAME)

void sh_script_set_enemy_ops(char *(*behavior_of)(const char *, const char *), void (*scan)(void))
{
    g_enemy_behavior = behavior_of;
    g_scan_entities = scan;
}

static int add_binding(shs_mod *m, const char *full, unsigned bit, char *behavior)
{
    int i, ok = 1;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < m->nbinds; i++) if (strcmp(m->binds[i].name, full) == 0) break;
    if (i == m->nbinds) {
        if (m->nbinds == m->cbinds) {
            int c = m->cbinds ? m->cbinds * 2 : 16;
            shs_bind *b = (shs_bind *)realloc(m->binds, (size_t)c * sizeof *b);
            if (!b) ok = 0;
            else { m->binds = b; m->cbinds = c; }
        }
        if (ok && !(m->binds[i].name = _strdup(full))) ok = 0;
        if (ok) {
            m->binds[i].kinds = 0;
            m->binds[i].behavior = behavior;
            behavior = NULL;
            m->nbinds++;
        }
    }
    if (ok) {
        m->binds[i].kinds |= bit;
        if ((bit == SH_SCRIPT_BIND_HIT || bit == SH_SCRIPT_BIND_WOUND) && !(m->routed_events & bit)) {
            m->routed_events |= bit;
            InterlockedIncrement(bit == SH_SCRIPT_BIND_HIT ? &g_hit_subscribers : &g_wound_subscribers);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    free(behavior);
    return ok;
}

static int add_bind(shs_mod *m, const char *full, unsigned bit)
{
    return add_binding(m, full, bit, NULL);
}

/* Push a lower-case copy of s (ASCII letters; any length) and return it. */
static const char *push_lower(lua_State *L, const char *s)
{
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (; *s; s++) luaL_addchar(&b, (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s);
    luaL_pushresult(&b);
    return lua_tostring(L, -1);
}

/* Append the function at `fn` to the list t[key] of the table at `t`. */
static void list_append(lua_State *L, int t, const char *key, int fn)
{
    if (lua_getfield(L, t, key) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, t, key);
    }
    lua_pushvalue(L, fn);
    lua_rawseti(L, -2, (lua_Integer)lua_rawlen(L, -2) + 1);
    lua_pop(L, 1);
}

/* on.spawn / think / remove / damage / death / pain / projectile (name, fn);
 * on.animation(name, notify, fn); on.frame_event(name, command, fn). */
static void append_handler(lua_State *L, int table, const char *key, const char *notify, int fn)
{
    if (notify) {
        if (lua_getfield(L, table, key) != LUA_TTABLE) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, table, key);
        }
        list_append(L, lua_gettop(L), notify, fn);
        lua_pop(L, 1);
    } else list_append(L, table, key, fn);
}

static int on_entity(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    int kind = (int)lua_tointeger(L, lua_upvalueindex(1));
    char call[24];
    const char *full, *notify = NULL;
    const char *alias = lua_tostring(L, lua_upvalueindex(2));
    int fn = SHS_KEYED(kind) ? 3 : 2;
    _snprintf_s(call, sizeof call, _TRUNCATE, "on.%s", SH_API_ENTITY_HOOKS[kind].name);
    call[sizeof call - 1] = 0;
    if (sh_script_realm() == SH_API_REALM_CLIENT)
        return 0;
    full = sh_script_check_name(L, 1, call, 0, NULL);
    if (alias && strcmp(alias + 1, full))
        return sh_script_refuse(L, "This enemy binding belongs to a different entityDef");
    if (kind == SHS_KIND_FRAME) {
        size_t n;
        const char *s = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &n) : NULL;
        if (!s || !n)
            sh_script_refuse(L, "\"on.frame_event\" needs the command name its ae_notify rows start with as its second value");
        if (strchr(s, ':') || strchr(s, ' '))
            sh_script_refuse(L, "\"on.frame_event\" needs a command name without \":\" or spaces");
        notify = push_lower(L, s);
    } else if (kind == SHS_KIND_ANIM) {
        size_t n;
        const char *s = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &n) : NULL;
        if (!s || !n)
            sh_script_refuse(L, "\"on.animation\" needs the notify text of an ae_notify row as its second value");
        (void)n;
        notify = push_lower(L, s);
    }
    if (lua_type(L, fn) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"%s\" needs a function as its %s value, got %s", call, fn == 3 ? "third" : "second",
                         lua_isnoneornil(L, fn) ? "nothing" : luaL_typename(L, fn));
    if (k_bits[kind] == SH_SCRIPT_BIND_WOUND && (!g_enable_wound_observer || !g_enable_wound_observer()))
        return sh_script_refuse(L, "The game's wound display is unavailable in this session");
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HANDLERS);
    lua_getfield(L, -1, SH_API_ENTITY_HOOKS[kind].name);
    append_handler(L, lua_gettop(L), full, notify, fn);
    if (alias) append_handler(L, lua_gettop(L), alias, notify, fn);
    if (!add_bind(m, full, k_bits[kind]) || (alias && !add_bind(m, alias, k_bits[kind])))
        luaL_error(L, "not enough memory");
    m->handlers++;
    return 0;
}

/* Bind Enemy SDK callbacks to the declared actor and its behavior during script registration, before
 * the first entity scan. Ordinary on.* handlers use their entityDef keys. */
static int on_enemy(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    const char *full;
    const char *alias;
    char *behavior;
    size_t n;
    int i;
    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        lua_getglobal(L, "on");
        return 1;
    }
    full = sh_script_check_name(L, 1, "enemy.bind", 0, NULL);
    alias = lua_pushfstring(L, "\1%s", full);
    behavior = !g_started && g_enemy_behavior ? g_enemy_behavior(m->salt, full) : NULL;
    n = strlen(m->salt);
    if (!behavior || _strnicmp(behavior, "mods/", 5) || _strnicmp(behavior + 5, m->salt, n) ||
        behavior[5 + n] != '/' || !behavior[6 + n]) {
        free(behavior);
        lua_getglobal(L, "on");
        return 1;
    }
    if (!add_binding(m, alias, 0, behavior)) return luaL_error(L, "not enough memory");
    lua_newtable(L);
    for (i = 0; i < SHS_KINDS; i++) {
        lua_pushinteger(L, i);
        lua_pushstring(L, alias);
        lua_pushcclosure(L, on_entity, 2);
        lua_setfield(L, -2, SH_API_ENTITY_HOOKS[i].name);
    }
    return 1;
}

int sh_script_enemy_bindings_ready(void)
{
    return InterlockedCompareExchange(&g_enemy_bindings, 0, 0) != 0;
}

sh_script_handle sh_script_enemy_record(uint32_t spawn_id, const char *behavior, int *full)
{
    int i, j, owner = -1;
    const char *alias = NULL;
    sh_script_handle h = 0;
    if (!behavior || _strnicmp(behavior, "mods/", 5) || !sh_script_enemy_bindings_ready()) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++) {
        shs_mod *m = g_modv[i];
        if (!m->in_map || m->status != SH_SCRIPT_RUNNING) continue;
        for (j = 0; j < m->nbinds; j++) {
            const shs_bind *b = &m->binds[j];
            if (!b->kinds || !b->behavior || _stricmp(behavior, b->behavior)) continue;
            if (alias) goto done;
            alias = b->name;
            owner = m->hook;
        }
    }
    if (alias) h = sh_script_handles_claim(owner, spawn_id, alias, full);
done:
    ReleaseSRWLockShared(&g_lock);
    return h;
}

sh_script_handle sh_script_record_actor(void *entity, uint32_t spawn_id, const char *const *mod_chain,
                                       int count, const char *(*behavior_of)(void *), int *full)
{
    if (count < 0) return 0;
    if (count) return sh_script_hooks_record(spawn_id, mod_chain, count, full);
    if (!entity || !behavior_of || !sh_script_enemy_bindings_ready()) return 0;
    return sh_script_enemy_record(spawn_id, behavior_of(entity), full);
}

static int on_input(lua_State *L)
{
    const char *name;
    size_t n;
    const char *s;
    if (sh_script_realm() == SH_API_REALM_CLIENT)
        return 0;
    s = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    if (!s || !n)
        sh_script_refuse(L, "\"on.input\" needs the name of a Script node as its first value");
    if (lua_type(L, 2) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"on.input\" needs a function as its second value, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    name = push_lower(L, s);
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HANDLERS);
    lua_getfield(L, -1, "input");
    list_append(L, lua_gettop(L), name, 2);
    shs_mod_of(L)->handlers++;
    return 0;
}

static int (*g_signal_known)(const char *event);
static void (*g_signal_wanted)(void);

void sh_script_set_signal_ops(int (*known)(const char *event), void (*wanted)(void))
{
    g_signal_known = known;
    g_signal_wanted = wanted;
}

/* Push the event's key (lower case, without snap_event_) and return it. */
static const char *push_signal_key(lua_State *L, const char *s)
{
    const char *low = push_lower(L, s);
    if (!strncmp(low, "snap_event_", 11)) {
        lua_pushstring(L, low + 11);
        lua_remove(L, -2);
        low = lua_tostring(L, -1);
    }
    return low;
}

static int on_signal(lua_State *L)
{
    const char *name;
    size_t n = 0;
    const char *s;
    if (sh_script_realm() == SH_API_REALM_CLIENT)
        return 0;
    s = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    if (!s || !n)
        sh_script_refuse(L, "\"on.signal\" needs the name of a SnapMap event as its first value, such as \"ai_killed\"");
    if (lua_type(L, 2) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"on.signal\" needs a function as its second value, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    name = push_signal_key(L, s);
    if (g_signal_known && !g_signal_known(name))
        sh_script_refuse(L, "\"on.signal\" found no SnapMap event named %s in the game", s);
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HANDLERS);
    lua_getfield(L, -1, "signal");
    list_append(L, lua_gettop(L), name, 2);
    lua_pushfstring(L, "signal:%s", name);
    if (!add_bind(shs_mod_of(L), lua_tostring(L, -1), SH_SCRIPT_BIND_SIGNAL)) luaL_error(L, "not enough memory");
    shs_mod_of(L)->handlers++;
    if (g_signal_wanted) g_signal_wanted();
    return 0;
}

/* ------------------------------------------- state-machine classes (script_fsm.h) */

#define SHS_REG_FSM "snapmap-plus.fsm"          /* "<kind>:<class>" -> function, or a state's table */
static const char *const k_fsm_kinds[] = { "condition", "snippet", "transition", "state" };

/* fsm.condition / snippet / transition (name, fn) and fsm.state(name, { enter, update, exit }): a class the game's
 * AI state machines ask for as smp.<kind>.<salt>.<name>.<n>. fn(demon, n) answers true or false (condition), the
 * link's code or false (transition), or a code for its machine or nothing (state). */
int sh_script_fsm_register(lua_State *L, int kind)
{
    const char *call = k_fsm_kinds[kind];
    size_t n = 0, i;
    const char *name;
    if (sh_script_realm() == SH_API_REALM_CLIENT)
        return 0;
    name = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    if (!name || !n)
        sh_script_refuse(L, "\"fsm.%s\" needs the class name as its first value, such as \"ATRON_UseGrenades\"", call);
    for (i = 0; i < n; i++) {
        int c = (unsigned char)name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            sh_script_refuse(L, "\"fsm.%s\" takes a class name of letters, digits and _ only; %s has another character",
                             call, name);
    }
    if (kind == SH_FSM_STATE) {
        if (lua_type(L, 2) != LUA_TTABLE)
            sh_script_refuse(L, "\"fsm.state\" needs a table with enter, update or exit functions as its second "
                                "value, got %s", lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    } else if (lua_type(L, 2) != LUA_TFUNCTION) {
        sh_script_refuse(L, "\"fsm.%s\" needs a function as its second value, got %s", call,
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    }
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_FSM) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_FSM);
    }
    lua_pushfstring(L, "%s:%s", call, name);
    lua_pushvalue(L, -1);
    if (lua_rawget(L, -3) != LUA_TNIL)
        sh_script_refuse(L, "\"fsm.%s\" was already given the class %s in this mod; a class is registered once", call,
                         name);
    lua_pop(L, 1);
    lua_pushvalue(L, 2);
    lua_rawset(L, -3);
    shs_mod_of(L)->handlers++;
    return 0;
}

/* The fsm rows' function until they move to the ai module, which then calls the export with the same upvalue. */
static int fsm_register(lua_State *L)
{
    return sh_script_fsm_register(L, (int)lua_tointeger(L, lua_upvalueindex(1)));
}

static int fsm_job(lua_State *L)
{
    sh_script_fsm_request *rq = (sh_script_fsm_request *)lua_touserdata(L, 1);
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_FSM) != LUA_TTABLE) return 0;
    lua_pushfstring(L, "%s:%s", k_fsm_kinds[rq->kind], rq->name);
    lua_rawget(L, -2);
    if (rq->kind == SH_FSM_STATE) {
        if (lua_type(L, -1) != LUA_TTABLE) return 0;
        lua_getfield(L, -1, rq->hook ? rq->hook : "update");
        if (lua_type(L, -1) != LUA_TFUNCTION) {      /* a state need not have every hook */
            rq->found = lua_isnil(L, -1);
            return 0;
        }
    } else if (lua_type(L, -1) != LUA_TFUNCTION) {
        return 0;
    }
    rq->found = 1;
    sh_script_push_entity(L, rq->self);
    lua_pushinteger(L, rq->index);
    shs_call_reset(shs_mod_of(L));
    lua_call(L, 2, 1);
    if (lua_type(L, -1) == LUA_TBOOLEAN) {
        rq->truth = lua_toboolean(L, -1);
    } else if (lua_type(L, -1) == LUA_TNUMBER) {
        rq->has_code = 1;
        rq->code = (int)lua_tonumber(L, -1);
        rq->truth = rq->code != 0;
    }
    return 0;
}

int sh_script_signal_post(const char *event, sh_script_handle self, sh_script_handle activator)
{
    int hooks[64], n = 0, i, j;
    size_t len = event ? strlen(event) : 0;
    if (!len) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods && n < 64; i++) {
        shs_mod *m = &(*g_modv[i]);
        if (m->status != SH_SCRIPT_RUNNING || m->hook < 0) continue;
        for (j = 0; j < m->nbinds; j++) {
            const char *b = m->binds[j].name;
            if ((m->binds[j].kinds & SH_SCRIPT_BIND_SIGNAL) && !strncmp(b, "signal:", 7) && !strcmp(b + 7, event)) {
                hooks[n++] = m->hook;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&g_lock);
    for (i = 0; i < n; i++) sh_script_queue_post(hooks[i], SH_SCRIPT_EV_SIGNAL, self, activator, 0, 0.0f, event, NULL);
    return n;
}

static sh_script_closer_fn *g_closers;
static int g_nclosers, g_cclosers;
static sh_script_mod_closer_fn *g_mod_closers;
static int g_nmod_closers, g_cmod_closers;
static sh_script_closer_fn *g_tickers;
static int g_ntickers, g_ctickers;

int sh_script_api_add_closer(sh_script_closer_fn fn)
{
    int i;
    if (!fn) return 0;
    for (i = 0; i < g_nclosers; i++) if (g_closers[i] == fn) return 1;
    if (g_nclosers == g_cclosers) {
        int cap = g_cclosers ? g_cclosers * 2 : 8;
        sh_script_closer_fn *grown = (sh_script_closer_fn *)realloc(g_closers, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        g_closers = grown;
        g_cclosers = cap;
    }
    g_closers[g_nclosers++] = fn;
    return 1;
}

int sh_script_api_add_mod_closer(sh_script_mod_closer_fn fn)
{
    int i;
    if (!fn) return 0;
    for (i = 0; i < g_nmod_closers; i++) if (g_mod_closers[i] == fn) return 1;
    if (g_nmod_closers == g_cmod_closers) {
        int cap = g_cmod_closers ? g_cmod_closers * 2 : 8;
        sh_script_mod_closer_fn *grown = (sh_script_mod_closer_fn *)realloc(g_mod_closers, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        g_mod_closers = grown;
        g_cmod_closers = cap;
    }
    g_mod_closers[g_nmod_closers++] = fn;
    return 1;
}

int sh_script_api_add_ticker(sh_script_closer_fn fn)
{
    int i;
    if (!fn) return 0;
    for (i = 0; i < g_ntickers; i++) if (g_tickers[i] == fn) return 1;
    if (g_ntickers == g_ctickers) {
        int cap = g_ctickers ? g_ctickers * 2 : 8;
        sh_script_closer_fn *grown = (sh_script_closer_fn *)realloc(g_tickers, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        g_tickers = grown;
        g_ctickers = cap;
    }
    g_tickers[g_ntickers++] = fn;
    return 1;
}

static int on_map(lua_State *L, const char *kind)
{
    if (lua_type(L, 1) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"on.%s\" needs a function, got %s", kind,
                         lua_isnoneornil(L, 1) ? "nothing" : luaL_typename(L, 1));
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HANDLERS);
    list_append(L, lua_gettop(L), kind, 1);
    shs_mod_of(L)->handlers++;
    return 0;
}

static int on_map_start(lua_State *L) { return on_map(L, "map_start"); }
static int on_map_end(lua_State *L) { return on_map(L, "map_end"); }

/* ------------------------------------------- engine-wide hook bus */

static volatile LONG g_hook_counts[SH_SCRIPT_HOOK_COUNT];
static void (*g_hook_wanted[SH_SCRIPT_HOOK_COUNT])(void);
static sh_script_hook_place_fn g_hook_place[SH_SCRIPT_HOOK_COUNT];
static void (*g_hook_idle[SH_SCRIPT_HOOK_COUNT])(void);

void sh_script_set_hook_idle(int kind, void (*idle)(void))
{
    if (kind >= 0 && kind < SH_SCRIPT_HOOK_COUNT) g_hook_idle[kind] = idle;
}

/* Take n handlers off hook `kind`; the last one going tells the hook's site it is idle (sh_script_set_hook_idle). */
static void hook_count_drop(int kind, LONG n)
{
    LONG left;
    if (n <= 0) return;
    left = InterlockedExchangeAdd(&g_hook_counts[kind], -n) - n;
    if (left <= 0 && left + n > 0 && g_hook_idle[kind]) g_hook_idle[kind]();
}

int sh_script_hook_active(int kind)
{
    if (kind < 0 || kind >= SH_SCRIPT_HOOK_COUNT) return 0;
    return InterlockedCompareExchange(&g_hook_counts[kind], 0, 0) > 0;
}

void sh_script_set_hook_wanted(int kind, void (*wanted)(void))
{
    if (kind >= 0 && kind < SH_SCRIPT_HOOK_COUNT) g_hook_wanted[kind] = wanted;
}

void sh_script_set_hook_place(int kind, sh_script_hook_place_fn place)
{
    if (kind >= 0 && kind < SH_SCRIPT_HOOK_COUNT) g_hook_place[kind] = place;
}

static int hook_kind_by_name(const char *name)
{
    int i;
    if (!name || !name[0]) return -1;
    for (i = 0; i < SH_SCRIPT_HOOK_COUNT; i++)
        if (_stricmp(name, SH_SCRIPT_HOOKS[i].name) == 0) return i;
    return -1;
}

/* Set or remove one named/entity-keyed hook in SHS_REG_HOOKS[kind]. */
static int hook_set(lua_State *L, int kind, int key_idx, int fn_idx, const char *call)
{
    shs_mod *m = shs_mod_of(L);
    shs_entity_ud *ent_key;
    int removing, existed;
    int t_bucket, t_fns, t_order;
    if (lua_type(L, key_idx) == LUA_TSTRING) {
        size_t n = 0;
        const char *s = lua_tolstring(L, key_idx, &n);
        if (!s || !n) sh_script_refuse(L, "\"%s\" needs a non-empty hook name or entity key", call);
    } else if ((ent_key = (shs_entity_ud *)luaL_testudata(L, key_idx, SHS_MT_ENTITY)) != NULL) {
        if (ent_key->dead || !ent_key->handle)
            sh_script_refuse(L, "\"%s\" was given an entity that is no longer in the map", call);
    } else {
        sh_script_refuse(L, "\"%s\" needs a hook name or entity as its key, got %s", call,
                         lua_isnoneornil(L, key_idx) ? "nothing" : luaL_typename(L, key_idx));
    }
    removing = lua_isnoneornil(L, fn_idx);
    if (!removing && lua_type(L, fn_idx) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"%s\" needs a function (or nil to remove), got %s", call, luaL_typename(L, fn_idx));
    /* A hook whose engine side cannot be placed would never fire: the registration says so instead of keeping a
     * handler that waits forever. */
    if (!removing && g_hook_place[kind]) {
        const char *why = g_hook_place[kind](kind);
        if (why)
            sh_script_refuse(L, "\"on.%s\" is not available in this game build: %s", SH_SCRIPT_HOOKS[kind].name,
                             why[0] ? why : "its engine site could not be placed");
    }

    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HOOKS);
    if (lua_rawgeti(L, -1, kind + 1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_newtable(L); lua_setfield(L, -2, "order");
        lua_newtable(L); lua_setfield(L, -2, "fns");
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, kind + 1);
    }
    t_bucket = lua_gettop(L);
    lua_getfield(L, t_bucket, "fns"); t_fns = lua_gettop(L);
    lua_getfield(L, t_bucket, "order"); t_order = lua_gettop(L);

    lua_pushvalue(L, key_idx);
    existed = (lua_rawget(L, t_fns) == LUA_TFUNCTION);
    lua_pop(L, 1);

    if (removing) {
        if (existed) {
            lua_pushvalue(L, key_idx);
            lua_pushnil(L);
            lua_rawset(L, t_fns);
            if (m->hook_counts[kind] > 0) {
                m->hook_counts[kind]--;
                hook_count_drop(kind, 1);
            }
        }
    } else {
        lua_pushvalue(L, key_idx);
        lua_pushvalue(L, fn_idx);
        lua_rawset(L, t_fns);
        if (!existed) {
            lua_pushvalue(L, key_idx);
            lua_rawseti(L, t_order, (lua_Integer)lua_rawlen(L, t_order) + 1);
            m->hook_counts[kind]++;
            m->handlers++;
            InterlockedIncrement(&g_hook_counts[kind]);
            if (g_hook_wanted[kind]) g_hook_wanted[kind]();
        }
    }
    lua_pop(L, 4);
    return 0;
}

static int hook_allowed_in_client(int kind)
{
    if (kind < 0 || kind >= SH_SCRIPT_HOOK_COUNT) return 0;
    if (SH_SCRIPT_HOOKS[kind].realm != SH_API_REALM_SERVER) return 1;
    if (kind == SH_SCRIPT_HOOK_PLAYER_INPUT) return 1;
    return 0;
}

static int on_hook_typed(lua_State *L)
{
    int kind = (int)lua_tointeger(L, lua_upvalueindex(1));
    char call[48];
    if (sh_script_realm() == SH_API_REALM_CLIENT && !hook_allowed_in_client(kind))
        return 0;
    _snprintf_s(call, sizeof call, _TRUNCATE, "on.%s", SH_SCRIPT_HOOKS[kind].name);
    return hook_set(L, kind, 1, 2, call);
}

static int on_hook_add(lua_State *L)
{
    const char *ev = lua_type(L, 1) == LUA_TSTRING ? lua_tostring(L, 1) : NULL;
    int kind = hook_kind_by_name(ev);
    if (kind < 0)
        sh_script_refuse(L, "\"on.add\" does not know a hook named \"%s\"", ev ? ev : "");
    if (sh_script_realm() == SH_API_REALM_CLIENT && !hook_allowed_in_client(kind))
        return 0;
    return hook_set(L, kind, 2, 3, "on.add");
}

void sh_script_set_event_unhook(int (*fn)(lua_State *L, int idx))
{
    g_event_unhook = fn;
}

static int on_hook_unhook(lua_State *L)
{
    const char *ev;
    int kind;
    if (g_event_unhook && lua_type(L, 1) == LUA_TUSERDATA && g_event_unhook(L, 1))
        return 0;
    ev = lua_type(L, 1) == LUA_TSTRING ? lua_tostring(L, 1) : NULL;
    if (g_event_unhook && ev && _stricmp(ev, "event") == 0) {
        if (!g_event_unhook(L, 2)) {
            if (sh_script_realm() == SH_API_REALM_CLIENT && lua_isnoneornil(L, 2))
                return 0;
            sh_script_refuse(L, "\"on.unhook\" for \"event\" needs the handle returned by on.event");
        }
        return 0;
    }
    kind = hook_kind_by_name(ev);
    if (kind < 0)
        sh_script_refuse(L, "\"on.unhook\" does not know a hook named \"%s\"", ev ? ev : "");
    if (sh_script_realm() == SH_API_REALM_CLIENT && !hook_allowed_in_client(kind))
        return 0;
    lua_pushnil(L);
    return hook_set(L, kind, 2, lua_gettop(L), "on.unhook");
}

typedef struct shs_hook_req {
    int kind;
    int compose;          /* SH_API_COMPOSE_*: how the hook's handlers combine */
    sh_script_hook_push_fn push_args;
    sh_script_hook_result_fn consume_result;
    void *ctx;
    int handled;
} shs_hook_req;

static __declspec(thread) int t_hook_depth;

static void dispatch_hooks_on_state(lua_State *L, shs_hook_req *rq)
{
    shs_mod *m = shs_mod_of(L);
    int base = lua_gettop(L);
    int t_bucket, t_fns, t_order, t_snap;
    lua_Integer i, n, nsnap = 0;

    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_HOOKS) != LUA_TTABLE) { lua_settop(L, base); return; }
    if (lua_rawgeti(L, -1, rq->kind + 1) != LUA_TTABLE) { lua_settop(L, base); return; }
    t_bucket = lua_gettop(L);
    lua_getfield(L, t_bucket, "fns"); t_fns = lua_gettop(L);
    lua_getfield(L, t_bucket, "order"); t_order = lua_gettop(L);
    n = (lua_Integer)lua_rawlen(L, t_order);
    if (n <= 0) { lua_settop(L, base); return; }

    /* Snapshot keys before entering Lua so callbacks that register/unhook or trigger nested
     * dispatches never see duplicate slots or leave newly appended keys behind a nil hole. */
    lua_createtable(L, (int)n, 0);
    t_snap = lua_gettop(L);
    for (i = 1; i <= n; i++) {
        lua_rawgeti(L, t_order, i);
        lua_rawseti(L, t_snap, ++nsnap);
    }

    for (i = 1; i <= nsnap; i++) {
        shs_entity_ud *ent_key;
        int key_idx, fn_idx, is_ent = 0, nargs = 0, call_base, nret;
        if (m->stop >= 0) break;
        lua_rawgeti(L, t_snap, i);
        key_idx = lua_gettop(L);
        lua_pushvalue(L, key_idx);
        if (lua_rawget(L, t_fns) != LUA_TFUNCTION) {
            lua_pop(L, 2);
            continue;
        }
        fn_idx = lua_gettop(L);
        ent_key = (shs_entity_ud *)luaL_testudata(L, key_idx, SHS_MT_ENTITY);
        if (ent_key) {
            if (ent_key->dead || !ent_key->handle || !sh_script_handle_entity((sh_script_handle)ent_key->handle)) {
                /* Auto-GC dead entity key */
                lua_pushvalue(L, key_idx);
                lua_pushnil(L);
                lua_rawset(L, t_fns);
                if (m->hook_counts[rq->kind] > 0) {
                    m->hook_counts[rq->kind]--;
                    hook_count_drop(rq->kind, 1);
                }
                lua_pop(L, 2);
                continue;
            }
            is_ent = 1;
        }
        call_base = lua_gettop(L);
        lua_pushvalue(L, fn_idx);
        if (is_ent) lua_pushvalue(L, key_idx);
        if (rq->push_args) nargs = rq->push_args(L, rq->ctx);
        if (m->charging <= 1) shs_call_reset(m);
        lua_call(L, is_ent + nargs, LUA_MULTRET);
        nret = lua_gettop(L) - call_base;
        /* notify: every handler runs and its returns are ignored; filter: a handler that cancels stops the rest (a
         * transform answers 0 and the next handler sees it); exclusive: the first handler that answers stops it. */
        if (rq->compose != SH_API_COMPOSE_NOTIFY && rq->consume_result &&
            sh_script_hook_compose_stops(rq->compose, rq->consume_result(L, call_base + 1, nret, rq->ctx))) {
            rq->handled = 1;
            break;
        }
        lua_settop(L, key_idx - 1);
    }

    /* Compact dead entries across the full current t_order only on the outermost dispatch. */
    if (t_hook_depth <= 1) {
        lua_Integer cur_n = (lua_Integer)lua_rawlen(L, t_order);
        lua_Integer write_i = 0;
        for (i = 1; i <= cur_n; i++) {
            lua_rawgeti(L, t_order, i);
            lua_pushvalue(L, -1);
            if (lua_rawget(L, t_fns) == LUA_TFUNCTION) {
                lua_pop(L, 1); /* pop fn, keep key */
                write_i++;
                if (write_i != i) lua_rawseti(L, t_order, write_i);
                else lua_pop(L, 1);
            } else {
                lua_pop(L, 2);
            }
        }
        for (i = write_i + 1; i <= cur_n; i++) {
            lua_pushnil(L);
            lua_rawseti(L, t_order, i);
        }
    }
    lua_settop(L, base);
}

static int hook_dispatch_job(lua_State *L)
{
    shs_hook_req *rq = (shs_hook_req *)lua_touserdata(L, 1);
    dispatch_hooks_on_state(L, rq);
    return 0;
}

int sh_script_hook_compose_stops(int compose, int answered)
{
    if (compose == SH_API_COMPOSE_NOTIFY) return 0;
    return answered != 0;
}

static sh_script_hook_choice_fn g_hook_choice;
static long g_hook_choice_rev;
static int g_hook_choice_read;                     /* g_hook_first holds the choices of g_hook_choice_rev */
static int g_hook_first[SH_SCRIPT_HOOK_COUNT];     /* per exclusive hook: the slot of the mod the map chose, or -1 */

void sh_script_set_hook_choice(sh_script_hook_choice_fn fn)
{
    g_hook_choice = fn;
    g_hook_choice_read = 0;
}

/* The mod the map chose for each exclusive hook, read again when the choices or the map's mods changed (the run
 * lock held). */
static void hook_choices_read(void)
{
    sh_script_hook_choice_fn choice = g_hook_choice;
    long rev = 0;
    int k, i;
    if (!choice) { for (k = 0; !g_hook_choice_read && k < SH_SCRIPT_HOOK_COUNT; k++) g_hook_first[k] = -1; g_hook_choice_read = 1; return; }
    (void)choice(NULL, NULL, 0, &rev);
    if (g_hook_choice_read && rev == g_hook_choice_rev) return;
    for (k = 0; k < SH_SCRIPT_HOOK_COUNT; k++) {
        char salt[SH_SCRIPT_SALT_CAP];
        g_hook_first[k] = -1;
        if (SH_SCRIPT_HOOKS[k].compose != SH_API_COMPOSE_EXCLUSIVE || !choice(SH_SCRIPT_HOOKS[k].name, salt, sizeof salt, NULL))
            continue;
        lower(salt);
        for (i = 0; i < g_nmods; i++)
            if (g_modv[i]->in_map && !strcmp(g_modv[i]->salt, salt)) g_hook_first[k] = i;
    }
    g_hook_choice_rev = rev;
    g_hook_choice_read = 1;
}

static int enter_run(void);
static void leave_run(void);
static int run_job(shs_mod *m, lua_CFunction job, void *ud);

int sh_script_hook_dispatch(int kind, sh_script_hook_push_fn push_args,
                            sh_script_hook_result_fn consume_result, void *ctx)
{
    shs_hook_req req;
    int i, already_running, step, first, last = -1;
    if (!sh_script_hook_active(kind)) return 0;
    if (t_hook_depth >= 4) return 0;
    already_running = (g_run_tid == GetCurrentThreadId());
    if (!already_running && !enter_run()) return 0;
    t_hook_depth++;
    req.kind = kind;
    req.compose = SH_SCRIPT_HOOKS[kind].compose;
    req.push_args = push_args;
    req.consume_result = consume_result;
    req.ctx = ctx;
    req.handled = 0;
    hook_choices_read();
    first = g_hook_first[kind] < g_nmods ? g_hook_first[kind] : -1;
    /* the mod the map chose, then the map's mods in the order it lists them */
    for (step = first >= 0 ? -1 : 0; !req.handled && !g_end_pending; step++) {
        shs_mod *m;
        if (step < 0) m = g_modv[first];
        else {
            int next = -1;
            for (i = 0; i < g_nmods; i++) {
                if (!g_modv[i]->in_map || i == first || g_modv[i]->row <= last) continue;
                if (next < 0 || g_modv[i]->row < g_modv[next]->row) next = i;
            }
            if (next < 0) break;
            m = g_modv[next];
            last = m->row;
        }
        if (!m->in_map || m->status != SH_SCRIPT_RUNNING || !m->L || m->hook_counts[kind] <= 0) continue;
        if (!already_running) {
            (void)run_job(m, hook_dispatch_job, &req);
        } else {
            /* Nested hook inside an active Lua call (e.g. Lua calling e:damage() triggering before_damage).
             * Preserve any outer deadline for this mod; close immediately only if this mod has no outer frame. */
            lua_State *L = m->L;
            int top = lua_gettop(L);
            int msgh, status;
            int was_charging = m->charging;
            if (m->stop >= 0) continue;
            if (!was_charging) {
                free(m->err_file);
                m->err_file = NULL;
                m->err_line = 0;
                shs_call_reset(m);
            }
            m->charging++;
            lua_pushcfunction(L, shs_msgh);
            msgh = lua_gettop(L);
            lua_pushcfunction(L, hook_dispatch_job);
            lua_pushlightuserdata(L, &req);
            status = lua_pcall(L, 1, 0, msgh);
            if (m->charging > 0) m->charging--;
            if (status != LUA_OK) {
                if (status == LUA_ERRMEM && m->stop < 0) m->stop = SH_SCRIPT_STOP_MEMORY;
                if (m->charging == 0) {
                    stop_from_error(m, L, status);
                    close_mod(m, SH_SCRIPT_STOPPED);
                    continue;
                }
                const char *msg = lua_isstring(L, -1) ? lua_tostring(L, -1) : "nested hook error";
                shs_log(m, msg);
            } else if (m->stop >= 0 && m->charging == 0) {
                lua_pushnil(L);
                stop_from_error(m, L, LUA_ERRRUN);
                close_mod(m, SH_SCRIPT_STOPPED);
                continue;
            }
            lua_settop(L, top);
        }
    }
    t_hook_depth--;
    if (!already_running) leave_run();
    return req.handled;
}

int sh_script_hook_post(int kind, const sh_script_event *ev)
{
    int hooks[64], n = 0, i;
    if (!ev || kind < 0 || kind >= SH_SCRIPT_HOOK_COUNT || !sh_script_hook_active(kind)) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods && n < 64; i++) {
        shs_mod *m = g_modv[i];
        if (!m->in_map || m->status != SH_SCRIPT_RUNNING || m->hook < 0) continue;
        if (m->hook_counts[kind] > 0) hooks[n++] = m->hook;
    }
    ReleaseSRWLockShared(&g_lock);
    for (i = 0; i < n; i++) sh_script_queue_push(hooks[i], ev);
    return n;
}

uint32_t sh_script_owner_thread(void)
{
    return (uint32_t)InterlockedCompareExchange(&g_script_tid, 0, 0);
}

int sh_script_call_on_state(lua_State *L, lua_CFunction job, void *ud)
{
    shs_mod *m;
    DWORD tid;
    int already_running, ok = 0;
    if (!L || !job || !g_active || g_end_pending) return 0;
    tid = GetCurrentThreadId();
    if (tid != (DWORD)InterlockedCompareExchange(&g_script_tid, 0, 0)) return 0;
    already_running = (g_run_tid == tid);
    if (!already_running && !enter_run()) return 0;
    if (g_active && !g_end_pending) {
        m = shs_mod_of(L);
        if (m && m->in_map && m->status == SH_SCRIPT_RUNNING && m->L == L) {
            if (!already_running) {
                ok = run_job(m, job, ud);
            } else {
                int top = lua_gettop(L);
                int msgh, status;
                int was_charging = m->charging;
                if (m->stop < 0) {
                    if (!was_charging) {
                        free(m->err_file);
                        m->err_file = NULL;
                        m->err_line = 0;
                        shs_call_reset(m);
                    }
                    m->charging++;
                    lua_pushcfunction(L, shs_msgh);
                    msgh = lua_gettop(L);
                    lua_pushcfunction(L, job);
                    lua_pushlightuserdata(L, ud);
                    status = lua_pcall(L, 1, 0, msgh);
                    if (m->charging > 0) m->charging--;
                    if (status == LUA_OK && m->stop < 0) {
                        ok = 1;
                        lua_settop(L, top);
                    } else if (m->charging == 0) {
                        if (status == LUA_OK) lua_pushnil(L);
                        stop_from_error(m, L, status == LUA_OK ? LUA_ERRRUN : status);
                        close_mod(m, SH_SCRIPT_STOPPED);
                    } else {
                        if (status == LUA_ERRMEM && m->stop < 0) m->stop = SH_SCRIPT_STOP_MEMORY;
                        if (status != LUA_OK) {
                            const char *msg = lua_isstring(L, -1) ? lua_tostring(L, -1) : "nested event error";
                            shs_log(m, msg);
                        }
                        lua_settop(L, top);
                    }
                }
            }
        }
    }
    if (!already_running) leave_run();
    return ok;
}

/* An assignment to a read-only namespace (upvalue: its sentence). */
static int namespace_newindex(lua_State *L)
{
    return sh_script_refuse(L, "%s", lua_tostring(L, lua_upvalueindex(1)));
}

/* Append one row; a row with the form, place and name of an earlier one takes its place. */
static int api_put(const sh_script_api_row *row)
{
    int i;
    for (i = 0; i < g_napi; i++)
        if (g_api[i].form == row->form && g_api[i].where == row->where && !strcmp(g_api[i].name, row->name)) {
            g_api[i] = *row;
            return 1;
        }
    if (g_napi == g_capi) {
        int cap = g_capi ? g_capi * 2 : 512;
        sh_script_api_row *grown = (sh_script_api_row *)realloc(g_api, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        g_api = grown;
        g_capi = cap;
    }
    g_api[g_napi++] = *row;
    return 1;
}

int sh_script_api_add_rows(const sh_script_api_row *rows, size_t count)
{
    size_t i;
    int t;
    if (!rows || !count) return 1;
    for (t = 0; t < g_napi_tables; t++) if (g_api_tables[t] == rows) return 1;
    if (g_napi_tables == g_capi_tables) {
        int cap = g_capi_tables ? g_capi_tables * 2 : 32;
        const sh_script_api_row **grown =
            (const sh_script_api_row **)realloc((void *)g_api_tables, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        g_api_tables = grown;
        g_capi_tables = cap;
    }
    for (i = 0; i < count; i++) if (!api_put(&rows[i])) return 0;
    g_api_tables[g_napi_tables++] = rows;
    return 1;
}

int sh_script_api_add(int form, const char *name, lua_CFunction fn)
{
    sh_script_api_row row;
    if ((form != SH_SCRIPT_API_GLOBAL && form != SH_SCRIPT_API_METHOD) || !fn || !name || !name[0]) return 0;
    memset(&row, 0, sizeof row);
    if (!(row.name = _strdup(name))) return 0;
    row.fn = fn;
    row.form = (unsigned char)form;
    row.where = form == SH_SCRIPT_API_METHOD ? SH_API_KIND_ENTITY : 0;
    row.since = 1;
    row.upvalue = SH_API_NO_UPVALUE;
    row.client_callable = 1;
    return api_put(&row);
}

/* Realm enforcement for co-op remote clients (M2 Client Presentation Realm):
 * allow client and shared rows, server rows explicitly marked client_callable
 * in src/sdk/api/<module>/*.json, and load-time declarative binders (on.*, fsm.*,
 * event_hook:remove, destructible) whose C implementations no-op cleanly in
 * SH_API_REALM_CLIENT so shared mod scripts never terminate their client VM;
 * refuse all imperative server-mutating rows with one clear sentence. */
static int row_declarative_noop_in_client(const sh_script_api_row *row)
{
    if (!row) return 0;
    if (row->form == SH_SCRIPT_API_FIELD) {
        if (row->where == SH_API_NS_ON ||
            row->where == SH_API_NS_FSM ||
            row->where == SH_API_NS_EVENT_HOOK)
            return 1;
    }
    if (row->form == SH_SCRIPT_API_GLOBAL && row->name &&
        strcmp(row->name, "destructible") == 0)
        return 1;
    return 0;
}

static int row_allowed_in_client(const sh_script_api_row *row)
{
    if (!row) return 0;
    if (row->realm != SH_API_REALM_SERVER) return 1;
    if (row->client_callable != 0) return 1;
    return row_declarative_noop_in_client(row);
}

static int realm_refuse_client(lua_State *L)
{
    const char *name = lua_tostring(L, lua_upvalueindex(1));
    return sh_script_refuse(L, "\"%s\" runs on the host; this peer is a client", name ? name : "?");
}

/* Push a row's function. A method is always a plain function (the generator gives an upvalue to no method), so
 * ent_wrong_kind can run one in its own place. */
static void push_row_fn(lua_State *L, const sh_script_api_row *row)
{
    if (sh_script_realm() == SH_API_REALM_CLIENT && !row_allowed_in_client(row)) {
        if (row->form == SH_SCRIPT_API_FIELD && row->where < SH_API_NS_COUNT)
            lua_pushfstring(L, "%s.%s", SH_API_NAMESPACES[row->where].name, row->name);
        else
            lua_pushstring(L, row->name);
        lua_pushcclosure(L, realm_refuse_client, 1);
        return;
    }
    if (row->upvalue == SH_API_NO_UPVALUE) { lua_pushcfunction(L, row->fn); return; }
    lua_pushinteger(L, row->upvalue);
    lua_pushcclosure(L, row->fn, 1);
}

void sh_script_api_fill(lua_State *L, int ns)
{
    int i;
    for (i = 0; i < g_napi; i++)
        if (g_api[i].form == SH_SCRIPT_API_FIELD && g_api[i].where == ns) {
            push_row_fn(L, &g_api[i]);
            lua_setfield(L, -2, g_api[i].name);
        }
}

/* 1 when `kind` is `of` or descends from it. */
static int kind_is(int kind, int of)
{
    for (; kind >= 0; kind = SH_API_KINDS[kind].parent) if (kind == of) return 1;
    return 0;
}

/* The method row `i` is the first of its name. */
static int method_first(int i)
{
    int j;
    for (j = 0; j < i; j++)
        if (g_api[j].form == SH_SCRIPT_API_METHOD && !strcmp(g_api[j].name, g_api[i].name)) return 0;
    return 1;
}

/* Push the refusal of the method named by row `i`: ent_wrong_kind over its name, the kinds that have it (worded
 * "a player and projectile") and the list of method tables at `list`. */
static void push_wrong_kind(lua_State *L, int list, int i)
{
    luaL_Buffer b;
    unsigned char has[SH_API_KIND_COUNT] = { 0 };
    int j, k, n = 0, total = 0;
    for (j = i; j < g_napi; j++)
        if (g_api[j].form == SH_SCRIPT_API_METHOD && !strcmp(g_api[j].name, g_api[i].name) && !has[g_api[j].where]) {
            has[g_api[j].where] = 1;
            total++;
        }
    lua_pushstring(L, g_api[i].name);
    luaL_buffinit(L, &b);
    luaL_addstring(&b, "a ");
    for (k = 0; k < SH_API_KIND_COUNT; k++) {          /* in the table's order of kinds, however modules registered */
        if (!has[k]) continue;
        if (n) luaL_addstring(&b, n == total - 1 ? " and " : ", ");
        luaL_addstring(&b, SH_API_KINDS[k].label);
        n++;
    }
    luaL_pushresult(&b);
    lua_pushvalue(L, list);
    lua_pushcclosure(L, ent_wrong_kind, 3);
}

/* Push the list ent_index closes over: for each kind a table of the methods a handle of that kind has (its own
 * and its ancestors') and a refusal for each method only other kinds have; last the untyped handle's table, where
 * every method is found (the first kind's when several have the name) and answers by its own check. */
static void push_method_tables(lua_State *L)
{
    int list, untyped, i, k;
    lua_createtable(L, SH_API_KIND_COUNT + 1, 0);
    list = lua_gettop(L);
    lua_newtable(L);
    untyped = lua_gettop(L);
    for (k = 0; k < SH_API_KIND_COUNT; k++) {
        lua_newtable(L);
        for (i = 0; i < g_napi; i++) {
            if (g_api[i].form != SH_SCRIPT_API_METHOD) continue;
            if (kind_is(k, g_api[i].where)) {
                push_row_fn(L, &g_api[i]);
                lua_setfield(L, -2, g_api[i].name);
            }
            if (g_api[i].where != k) continue;
            if (lua_getfield(L, untyped, g_api[i].name) == LUA_TNIL) {
                push_row_fn(L, &g_api[i]);
                lua_setfield(L, untyped, g_api[i].name);
            }
            lua_pop(L, 1);
        }
        lua_rawseti(L, list, SHS_KIND_SLOT(k));
    }
    lua_rawseti(L, list, SHS_UNTYPED_SLOT);
    for (i = 0; i < g_napi; i++) {
        if (g_api[i].form != SH_SCRIPT_API_METHOD || !method_first(i)) continue;
        push_wrong_kind(L, list, i);
        for (k = 0; k < SH_API_KIND_COUNT; k++) {
            lua_rawgeti(L, list, SHS_KIND_SLOT(k));
            if (lua_getfield(L, -1, g_api[i].name) == LUA_TNIL) {
                lua_pushvalue(L, -3);
                lua_setfield(L, -3, g_api[i].name);
            }
            lua_pop(L, 2);
        }
        lua_pop(L, 1);
    }
}

static sh_script_opener_fn *g_openers;
static int g_nopeners, g_copeners;

int sh_script_api_add_opener(sh_script_opener_fn fn)
{
    int i;
    if (!fn) return 0;
    for (i = 0; i < g_nopeners; i++) if (g_openers[i] == fn) return 1;
    if (g_nopeners == g_copeners) {
        int cap = g_copeners ? g_copeners * 2 : 8;
        sh_script_opener_fn *grown = (sh_script_opener_fn *)realloc(g_openers, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        g_openers = grown;
        g_copeners = cap;
    }
    g_openers[g_nopeners++] = fn;
    return 1;
}

/* ------------------------------------------------------------- opening */

#include "script_api_core_runtime.gen.h"

static int job_open(lua_State *L)
{
    uint64_t seed = *(uint64_t *)lua_touserdata(L, 1);
    int i;
    /* the runtime's own rows: on.*, fsm.*, the clock and timers */
    if (!sh_script_api_add_rows(k_api_core_runtime, K_API_CORE_RUNTIME_COUNT)) luaL_error(L, "not enough memory");
    shs_api_register_base();
    shs_open_libs(L, seed);
    /* handler tables */
    lua_newtable(L);
    for (i = 0; i < SHS_KINDS; i++) { lua_newtable(L); lua_setfield(L, -2, SH_API_ENTITY_HOOKS[i].name); }
    lua_newtable(L); lua_setfield(L, -2, "input");
    lua_newtable(L); lua_setfield(L, -2, "signal");
    lua_newtable(L); lua_setfield(L, -2, "map_start");
    lua_newtable(L); lua_setfield(L, -2, "map_end");
    lua_newtable(L); lua_setfield(L, -2, "missed");
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_HANDLERS);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_HOOKS);
    /* entity objects: one per handle while its entity lives, so e.state
     * lasts; each goes when the handle table releases its entity */
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_ENTS);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_LIVE);
    luaL_newmetatable(L, SHS_MT_ENTITY);
    push_method_tables(L);
    lua_pushcclosure(L, ent_index, 1); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, ent_newindex); lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, ent_tostring); lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    /* the API table's global functions */
    for (i = 0; i < g_napi; i++) if (g_api[i].form == SH_SCRIPT_API_GLOBAL) {
        push_row_fn(L, &g_api[i]);
        lua_setglobal(L, g_api[i].name);
    }
    /* what other modules set up in a state themselves (sh_script_api_add_opener) */
    for (i = 0; i < g_nopeners; i++) g_openers[i](L);
    /* the API guard's record of the globals read that are not set (global_missing) */
    lua_pushglobaltable(L);
    lua_newtable(L);
    lua_pushcfunction(L, global_missing);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_pop(L, 1);
    /* the API table's global namespaces; "on" also gets the hook rows of both buses */
    for (i = 0; i < SH_API_NS_COUNT; i++) {
        int k, rows = i == SH_API_NS_ON;
        if (!SH_API_NAMESPACES[i].global) continue;
        for (k = 0; k < g_napi && !rows; k++) rows = g_api[k].form == SH_SCRIPT_API_FIELD && g_api[k].where == i;
        if (!rows) continue;                         /* its module is not part of this build */
        lua_newtable(L);
        sh_script_api_fill(L, i);
        if (i == SH_API_NS_ON) {
            for (k = 0; k < SH_API_EHOOK_COUNT; k++) {
                lua_pushinteger(L, k);
                lua_pushcclosure(L, on_entity, 1);
                lua_setfield(L, -2, SH_API_ENTITY_HOOKS[k].name);
            }
            for (k = 0; k < SH_SCRIPT_HOOK_COUNT; k++) {
                lua_pushinteger(L, k);
                lua_pushcclosure(L, on_hook_typed, 1);
                lua_setfield(L, -2, SH_SCRIPT_HOOKS[k].name);
            }
        }
        if (SH_API_NAMESPACES[i].readonly) {         /* a proxy, so the table itself cannot be edited */
            lua_newtable(L);
            lua_newtable(L);
            lua_pushvalue(L, -3);
            lua_setfield(L, -2, "__index");
            lua_pushstring(L, SH_API_NAMESPACES[i].readonly);
            lua_pushcclosure(L, namespace_newindex, 1);
            lua_setfield(L, -2, "__newindex");
            lua_pushboolean(L, 0);
            lua_setfield(L, -2, "__metatable");
            lua_setmetatable(L, -2);
            lua_remove(L, -2);
        }
        lua_setglobal(L, SH_API_NAMESPACES[i].name);
    }
    return 0;
}

static void open_failed(shs_mod *m, const char *what)
{
    stop_line(m, "", 0, what, "Restart the map; if it happens again, restart the game");
}

/* -------------------------------------------------------------- loading */

typedef struct { char **names; int n, cap, total; } shs_list;

static void list_keep(shs_list *l, const char *relpath)
{
    char *copy;
    if (l->n == l->cap) {
        int c = l->cap ? l->cap * 2 : 16;
        char **p = (char **)realloc(l->names, (size_t)c * sizeof *p);
        if (!p) return;
        l->names = p;
        l->cap = c;
    }
    if ((copy = _strdup(relpath)) != NULL) l->names[l->n++] = copy;
}

static void list_free(shs_list *l)
{
    int i;
    for (i = 0; i < l->n; i++) free(l->names[i]);
    free(l->names);
    l->names = NULL;
    l->n = l->cap = 0;
}

static void list_cb(void *ctx, const char *relpath)
{
    shs_list *l = (shs_list *)ctx;
    size_t n = relpath ? strlen(relpath) : 0;
    l->total++;
    if (n < 5 || strchr(relpath, '/') || strchr(relpath, '\\')) return;
    if (_stricmp(relpath + n - 4, ".lua") != 0) return;
    list_keep(l, relpath);
}

static int name_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

typedef struct { const char *relpath; const char *text; size_t len; } shs_file_job;

int shs_load_file(lua_State *L, shs_mod *m, const char *relpath)
{
    char *chunk, *text = NULL;
    size_t len = 0, i;
    int r, status;
    lua_pushfstring(L, "=scripts\\%s", relpath);   /* the chunk name, whole, held on the stack */
    chunk = (char *)lua_tostring(L, -1);
    for (i = 0; chunk[i]; i++) if (chunk[i] == '/') chunk[i] = '\\';
    if (!m->source || !m->source->read) {
        lua_pushfstring(L, "%s: the file could not be read", chunk + 1);
        lua_remove(L, -2);
        return LUA_ERRFILE;
    }
    r = m->source->read(m->source->context, m->salt, relpath, &text, &len);
    if (r <= 0) {
        lua_pushfstring(L, r == 0 ? "%s: the file is not in this mod" : "%s: the file could not be read", chunk + 1);
        lua_remove(L, -2);
        return LUA_ERRFILE;
    }
    {
        const char *t = text;                 /* a UTF-8 byte order mark is not Lua */
        size_t n = len;
        if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) { t += 3; n -= 3; }
        status = luaL_loadbufferx(L, t, n, chunk, "t");
    }
    lua_remove(L, -2);   /* the chunk name; the loaded function or the error stays on top */
    if (m->source->release) m->source->release(m->source->context, text);
    return status;
}

/* Job: read, check and run one entry file. */
static int job_file(lua_State *L)
{
    shs_file_job *f = (shs_file_job *)lua_touserdata(L, 1);
    shs_mod *m = shs_mod_of(L);
    int status = shs_load_file(L, m, f->relpath);
    if (status != LUA_OK) return lua_error(L);
    call_handler(L, 0);
    return 0;
}

/* Job: call every function of H[kind]. */
static int job_list(lua_State *L)
{
    const char *kind = (const char *)lua_touserdata(L, 1);
    if (push_handlers(L, kind, NULL)) call_list(L, lua_gettop(L), 0, 0);
    return 0;
}

/* Read the entry file's text once for the api check (a refusal is a stop
 * with the file and line, before anything runs). */
static int check_api_file(shs_mod *m, const char *relpath, const char *file);

static int check_api(shs_mod *m, const char *relpath)
{
    char *file;
    size_t i;
    int ok;
    if (!(file = sh_textf("scripts\\%s", relpath))) return 0;
    for (i = 0; file[i]; i++) if (file[i] == '/') file[i] = '\\';
    ok = check_api_file(m, relpath, file);
    free(file);
    return ok;
}

static int check_api_file(shs_mod *m, const char *relpath, const char *file)
{
    char *text = NULL;
    size_t len = 0;
    long version = 0;
    int line = 1, r, ok;
    r = m->source->read(m->source->context, m->salt, relpath, &text, &len);
    if (r <= 0) {
        stop_line(m, file, 0, "the file could not be read, so this mod's scripts did not run",
                  "Press Refresh in the Mods tab and play the map again");
        return 0;
    }
    if (len >= 4 && memcmp(text, "\x1bLua", 4) == 0) {
        if (m->source->release) m->source->release(m->source->context, text);
        stop_line(m, file, 0, "the file is compiled Lua, not script text, so it did not run",
                  "Put the .lua source text in the file");
        return 0;
    }
    ok = sh_script_api_declared(text, len, &version, &line);
    if (m->source->release) m->source->release(m->source->context, text);
    if (!ok) {
        stop_line(m, file, line, "the file does not start with \"api = 1\", so it did not run",
                  "Add \"api = 1\" as its first line");
        return 0;
    }
    if (version > SH_SCRIPT_API_VERSION) {
        char what[200];
        _snprintf_s(what, sizeof what, _TRUNCATE, "the file asks for scripting version %ld, but this Snapmap+ has version %d, so it did not run",
                  version, SH_SCRIPT_API_VERSION);
        what[sizeof what - 1] = 0;
        stop_line(m, file, line, what, "Update Snapmap+ to run it");
        return 0;
    }
    if (version < 1) {
        char what[160];
        _snprintf_s(what, sizeof what, _TRUNCATE, "the file asks for scripting version %ld, which does not exist, so it did not run", version);
        what[sizeof what - 1] = 0;
        stop_line(m, file, line, what, "Write \"api = 1\"");
        return 0;
    }
    return 1;
}

static void free_mod_tables(shs_mod *m)
{
    int i;
    for (i = 0; i < m->nents; i++) free(m->ents[i].chain);
    free(m->ents);
    m->ents = NULL;
    m->nents = m->cents = 0;
    shs_timers_free(m);
}

static void set_status(shs_mod *m, int status)
{
    AcquireSRWLockExclusive(&g_lock);
    m->status = status;
    ReleaseSRWLockExclusive(&g_lock);
}

/* Close the state and drop what the map held for it; keep the log. Its
 * queue closes, so hooks stop routing records to it. */
static void close_mod(shs_mod *m, int status)
{
    if (m->L) {
        lua_sethook(m->L, NULL, 0, 0);
        lua_close(m->L);
        m->L = NULL;
    }
    free_mod_tables(m);
    if (m->hook >= 0) sh_script_queue_close(m->hook);
    AcquireSRWLockExclusive(&g_lock);
    m->status = status;
    m->prepared = 0;
    if (m->routed_events & SH_SCRIPT_BIND_HIT) InterlockedDecrement(&g_hit_subscribers);
    if (m->routed_events & SH_SCRIPT_BIND_WOUND) InterlockedDecrement(&g_wound_subscribers);
    m->routed_events = 0;
    {
        int hk;
        for (hk = 0; hk < SH_SCRIPT_HOOK_COUNT; hk++) {
            if (m->hook_counts[hk] > 0) {
                hook_count_drop(hk, m->hook_counts[hk]);
                m->hook_counts[hk] = 0;
            }
        }
    }
    {
        int k;
        for (k = 0; k < m->nbinds; k++) {
            free(m->binds[k].name);
            free(m->binds[k].behavior);
        }
    }
    free(m->binds);
    m->binds = NULL;
    m->nbinds = m->cbinds = 0;
    ReleaseSRWLockExclusive(&g_lock);
    {
        int mc;
        for (mc = 0; mc < g_nmod_closers; mc++) g_mod_closers[mc](m->salt);
    }
}

/* The first tick of the map: open the state, run the entry files in name
 * order, then the map_start handlers. */
static void open_mod(shs_mod *m)
{
    int i;
    m->prepared = 0;
    m->stop = -1;
    m->charging = 0;
    m->mem = 0;
    m->files_run = 0;
    m->handlers = 0;
    m->L = lua_newstate(shs_alloc, m);
    if (!m->L) {
        open_failed(m, "there was not enough memory to start this mod's scripts");
        close_mod(m, SH_SCRIPT_STOPPED);
        return;
    }
    *(shs_mod **)lua_getextraspace(m->L) = m;
    lua_sethook(m->L, shs_hook, LUA_MASKCOUNT, SH_SCRIPT_HOOK_STRIDE);
    set_status(m, SH_SCRIPT_RUNNING);
    if (!run_job(m, job_open, &m->seed)) return;
    for (i = 0; i < m->nfiles; i++) {
        shs_file_job f;
        if (!check_api(m, m->files[i])) { close_mod(m, SH_SCRIPT_STOPPED); return; }
        f.relpath = m->files[i];
        f.text = NULL;
        f.len = 0;
        if (!run_job(m, job_file, &f)) return;
        m->files_run++;
    }
    run_job(m, job_list, (void *)"map_start");
}

static void free_files(shs_mod *m)
{
    int i;
    for (i = 0; i < m->nfiles; i++) free(m->files[i]);
    free(m->files);
    m->files = NULL;
    m->nfiles = 0;
}

/* List the mod's scripts and register it with the hooks. 1 when it has
 * entry files and a slot; 0 otherwise (a reason is in its log when there is
 * one to give). */
static int prepare_mod(shs_mod *m)
{
    shs_list files;
    int n;
    memset(&files, 0, sizeof files);
    m->source = g_source;
    if (!g_source || !g_source->list || !g_source->read) return 0;
    n = g_source->list(g_source->context, m->salt, list_cb, &files);
    if (n < 0) {
        stop_line(m, "", 0, "this mod's scripts could not be read, so they did not run",
                  "Press Refresh in the Mods tab and play the map again");
        set_status(m, SH_SCRIPT_STOPPED);
        list_free(&files);
        return 0;
    }
    if (!files.n) { list_free(&files); return 0; }
    qsort(files.names, (size_t)files.n, sizeof *files.names, name_cmp);
    n = sh_script_hooks_mod_add(m->salt, m->name);
    AcquireSRWLockExclusive(&g_lock);              /* read by owner queries on any thread */
    m->hook = n;
    ReleaseSRWLockExclusive(&g_lock);
    if (m->hook < 0) {
        open_failed(m, "this mod's scripts could not be started in this map");
        set_status(m, SH_SCRIPT_STOPPED);
        list_free(&files);
        return 0;
    }
    m->files = files.names;                    /* the mod keeps the names */
    files.names = NULL;
    m->nfiles = files.n;
    m->files_found = files.n;
    m->prepared = 1;
    return 1;
}

/* ------------------------------------------------------------- the map */

static int enter_run(void)
{
    if (g_run_tid == GetCurrentThreadId()) return 0;
    AcquireSRWLockExclusive(&g_run);
    g_run_tid = GetCurrentThreadId();
    return 1;
}

static void end_all(int run_end_handlers);

static void leave_run(void)
{
    if (g_end_pending) { g_end_pending = 0; end_all(g_end_handlers); }
    g_run_tid = 0;
    ReleaseSRWLockExclusive(&g_run);
}

static int find_slot(const char *salt)
{
    int i, free_slot = -1;
    for (i = 0; i < g_nmods; i++) {
        if ((*g_modv[i]).salt[0] && strcmp((*g_modv[i]).salt, salt) == 0) return i;
        if (free_slot < 0 && !(*g_modv[i]).salt[0]) free_slot = i;
    }
    if (free_slot >= 0) return free_slot;
    /* a new salt: one more mod (the table grows; readers hold g_lock) */
    {
        shs_mod *m = (shs_mod *)calloc(1, sizeof *m);
        if (!m) return -1;
        AcquireSRWLockExclusive(&g_lock);
        if (g_nmods == g_cmods) {
            int cap = g_cmods ? g_cmods * 2 : 16;
            shs_mod **grown = (shs_mod **)realloc(g_modv, (size_t)cap * sizeof *grown);
            if (!grown) { ReleaseSRWLockExclusive(&g_lock); free(m); return -1; }
            g_modv = grown;
            g_cmods = cap;
        }
        m->hook = -1;
        g_modv[g_nmods] = m;
        i = g_nmods++;
        ReleaseSRWLockExclusive(&g_lock);
        return i;
    }
}

static void start_all(void)
{
    int i;
    for (i = 0; i < g_nmods && !g_end_pending; i++)
        if ((*g_modv[i]).in_map && (*g_modv[i]).prepared) open_mod(&(*g_modv[i]));
    g_started = 1;
    if (!g_end_pending) {
        for (i = 0; i < g_nmods; i++) {
            shs_mod *m = g_modv[i];
            int j;
            for (j = 0; j < m->nbinds; j++)
                if (m->binds[j].behavior && m->binds[j].kinds) { InterlockedExchange(&g_enemy_bindings, 1); break; }
        }
        if (sh_script_realm() != SH_API_REALM_CLIENT && g_scan_entities) g_scan_entities();
    }
}

int sh_script_map_prepare(const sh_script_mod_desc *mods, int n, const sh_script_source *source,
                          uint64_t seed)
{
    int i, prepared = 0;
    if (!g_qpf) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = f.QuadPart ? f.QuadPart : 1; }
    if (!enter_run()) return 0;
    end_all(1);
    sh_script_hooks_mods_reset();
    sh_script_handles_reset();
    g_now = 0;
    g_dt = 0;
    g_source = source;
    for (i = 0; i < n && mods; i++) {
        int slot;
        shs_mod *m;
        char salt[SH_SCRIPT_SALT_CAP];
        if (!mods[i].salt || !mods[i].salt[0] || strlen(mods[i].salt) >= SH_SCRIPT_SALT_CAP) continue;
        copyz(salt, sizeof salt, mods[i].salt);
        lower(salt);
        slot = find_slot(salt);
        if (slot < 0) continue;
        m = &(*g_modv[slot]);
        if (m->in_map) continue;                 /* listed twice */
        AcquireSRWLockExclusive(&g_lock);
        log_free(m);
        free(m->stop_line);
        free(m->name);
        free(m->last_src);
        free(m->err_file);
        memset(m, 0, sizeof *m);
        copyz(m->salt, sizeof m->salt, salt);
        m->name = _strdup(mods[i].name && mods[i].name[0] ? mods[i].name : salt);
        if (!m->name) { m->salt[0] = 0; ReleaseSRWLockExclusive(&g_lock); continue; }
        m->in_map = 1;
        m->row = i;
        m->stop = -1;
        m->hook = -1;
        m->seed = seed;
        ReleaseSRWLockExclusive(&g_lock);
        if (prepare_mod(m)) prepared++;
    }
    g_active = 1;
    g_hook_choice_read = 0;                                /* the map's mods changed: its choices are read again */
    InterlockedExchange(&g_script_tid, (LONG)GetCurrentThreadId());
    leave_run();
    return prepared;
}

int sh_script_map_open(void)
{
    sh_script_mod_desc *d = NULL;
    const sh_script_source *source = NULL;
    uint64_t seed = 0;
    int n, cap = 32, r;
    if (!g_provider) return 0;
    for (;;) {
        sh_script_mod_desc *grown = (sh_script_mod_desc *)realloc(d, (size_t)cap * sizeof *d);
        if (!grown) { free(d); return -1; }
        d = grown;
        memset(d, 0, (size_t)cap * sizeof *d);
        n = g_provider(g_provider_ctx, d, cap, &source, &seed);
        if (n <= cap) break;
        cap = n;                                  /* the provider counts every mod: ask again with room */
    }
    r = n < 0 ? -1 : sh_script_map_prepare(d, n, source, seed);
    free(d);
    return r;
}

int sh_script_map_start(const sh_script_mod_desc *mods, int n, const sh_script_source *source,
                        uint64_t seed, double now)
{
    int i, running = 0;
    sh_script_map_prepare(mods, n, source, seed);
    if (!enter_run()) return 0;
    g_now = now;
    start_all();
    leave_run();
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++) if ((*g_modv[i]).in_map && (*g_modv[i]).status == SH_SCRIPT_RUNNING) running++;
    ReleaseSRWLockShared(&g_lock);
    return running;
}

int sh_script_active(void)
{
    int i, any = 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++)
        if ((*g_modv[i]).in_map && ((*g_modv[i]).status == SH_SCRIPT_RUNNING || (*g_modv[i]).prepared)) any = 1;
    ReleaseSRWLockShared(&g_lock);
    return g_active && any;
}

int sh_script_started(void)
{
    return g_started;
}

static void end_all(int run_end_handlers)
{
    int i;
    InterlockedExchange(&g_enemy_bindings, 0);
    for (i = 0; i < g_nmods; i++) {
        shs_mod *m = &(*g_modv[i]);
        if (m->status == SH_SCRIPT_RUNNING && m->L && run_end_handlers && g_started) {
            if (run_job(m, job_list, (void *)"map_end")) close_mod(m, SH_SCRIPT_ENDED);
        }
        if (m->L) close_mod(m, m->status == SH_SCRIPT_STOPPED ? SH_SCRIPT_STOPPED : SH_SCRIPT_ENDED);
        else if (m->prepared) close_mod(m, m->status);   /* prepared, never started: nothing ran */
        free_files(m);
        AcquireSRWLockExclusive(&g_lock);
        m->in_map = 0;
        m->hook = -1;
        ReleaseSRWLockExclusive(&g_lock);
    }
    g_active = 0;
    g_started = 0;
    InterlockedExchange(&g_script_tid, 0);
    for (i = 0; i < g_nclosers; i++) g_closers[i]();
}

void sh_script_map_close(int run_end_handlers)
{
#ifdef SH_DIAG
    sh_diag_hold_entity = NULL;               /* a development hold ends with the map */
#endif
    if (g_run_tid == GetCurrentThreadId()) { g_end_pending = 1; g_end_handlers = run_end_handlers; return; }
    if (!enter_run()) return;
    end_all(run_end_handlers);
    leave_run();
}

void sh_script_map_end(void)
{
    sh_script_map_close(1);
}

/* ------------------------------------------------------------ bindings */

int sh_script_binds(const char *full_name, char *salt_out, size_t cap, unsigned *kinds)
{
    int i, j, found = 0;
    if (!full_name) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods && !found; i++) {
        shs_mod *m = &(*g_modv[i]);
        if (m->status != SH_SCRIPT_RUNNING) continue;
        for (j = 0; j < m->nbinds; j++) if (_stricmp(m->binds[j].name, full_name) == 0) {
            if (salt_out) copyz(salt_out, cap, m->salt);
            if (kinds) *kinds = m->binds[j].kinds;
            found = 1;
            break;
        }
    }
    ReleaseSRWLockShared(&g_lock);
    return found;
}

/* 1 when the mod binds any name of the (lower-case) chain. */
static int chain_bound(shs_mod *m, const char *chain)
{
    const char *p = chain;
    int bound = 0;
    AcquireSRWLockShared(&g_lock);
    while (p && *p && !bound) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        int j;
        for (j = 0; j < m->nbinds && !bound; j++)
            if (strlen(m->binds[j].name) == n && _strnicmp(m->binds[j].name, p, n) == 0) bound = 1;
        p = e ? e + 1 : NULL;
    }
    ReleaseSRWLockShared(&g_lock);
    return bound;
}

/* ------------------------------------------------------------ the tick */

static int find_ent(shs_mod *m, uint64_t handle)
{
    int i;
    for (i = 0; i < m->nents; i++) if (m->ents[i].handle == handle) return i;
    return -1;
}

/* Call H[kind][name] for each name of the chain with the values at
 * args..args+nargs-1 (the entity first). */
static void call_chain(lua_State *L, const char *kind, const char *chain, int args, int nargs)
{
    const char *p = chain;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n) {
            lua_pushlstring(L, p, n);              /* the name, whatever its length */
            if (push_handlers(L, kind, lua_tostring(L, -1))) call_list(L, lua_gettop(L), args, nargs);
            lua_pop(L, 2);
        }
        p = e ? e + 1 : NULL;
    }
}

static void push_vec3(lua_State *L, const float *v)
{
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, v[0]); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v[1]); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v[2]); lua_setfield(L, -2, "z");
}

static void push_hit(lua_State *L, const sh_script_event *ev, sh_script_handle attacker)
{
    lua_createtable(L, 0, 7);
    sh_script_push_entity(L, attacker);
    lua_setfield(L, -2, "attacker");
    sh_script_push_entity(L, ev->third);
    lua_setfield(L, -2, "inflictor");
    lua_pushnumber(L, (lua_Number)ev->amount);
    lua_setfield(L, -2, "amount");
    lua_pushstring(L, ev->text);
    lua_setfield(L, -2, "damage");
    lua_pushstring(L, ev->text2);
    lua_setfield(L, -2, "location");
    if (ev->flags & SH_SCRIPT_EVF_VEC) {
        push_vec3(L, ev->vec);
        lua_setfield(L, -2, "direction");
    }
    if (ev->flags & SH_SCRIPT_EVF_DEATH_ORIGIN) {
        push_vec3(L, ev->vec + 3);
        lua_setfield(L, -2, "origin");
    }
}

/* An ae_notify text "<command>:<a>:<b>" as frame-event arguments: the
 * pieces after the command, each a number when it reads as one, else the
 * text as written in the row. Pushes the table. */
static void push_frame_args(lua_State *L, const char *text)
{
    const char *p = strchr(text, ':');
    lua_Integer i = 0;
    lua_newtable(L);
    while (p) {
        const char *q = strchr(p + 1, ':');
        size_t n = q ? (size_t)(q - p - 1) : strlen(p + 1);
        lua_pushlstring(L, p + 1, n);
        if (n && lua_stringtonumber(L, lua_tostring(L, -1))) lua_remove(L, -2);
        lua_rawseti(L, -2, ++i);
        p = q;
    }
}

/* Call H[kind][name][key] for each name of the chain (anim, frame_event)
 * with the values at args..args+nargs-1. */
static void call_chain_keyed(lua_State *L, const char *kind, const char *chain, const char *key, int args, int nargs)
{
    const char *p = chain;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n) {
            lua_pushlstring(L, p, n);              /* the name, whatever its length */
            if (push_handlers(L, kind, lua_tostring(L, -1))) {
                if (lua_getfield(L, -1, key) == LUA_TTABLE) call_list(L, lua_gettop(L), args, nargs);
                lua_pop(L, 1);
            }
            lua_pop(L, 2);
        }
        p = e ? e + 1 : NULL;
    }
}

static void input_missed(lua_State *L, shs_mod *m, const char *node)
{
    luaL_Buffer list;
    int count = 0, top = lua_gettop(L);
    push_handlers(L, "missed", NULL);
    if (lua_getfield(L, -1, node) != LUA_TNIL) { lua_settop(L, top); return; }
    lua_pop(L, 1);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, node);
    lua_pop(L, 1);
    luaL_buffinit(L, &list);
    if (push_handlers(L, "input", NULL)) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_type(L, -2) == LUA_TSTRING) {
                const char *k = lua_tostring(L, -2);
                lua_pop(L, 1);
                if (count++) luaL_addstring(&list, ", ");
                luaL_addstring(&list, k);
            } else {
                lua_pop(L, 1);
            }
        }
    }
    lua_pop(L, 1);
    luaL_pushresult(&list);
    if (count) lua_pushfstring(L, "Script node \"%s\" (%s): no script handles it. The script handles: %s.", node, m->name,
                               lua_tostring(L, -1));
    else lua_pushfstring(L, "Script node \"%s\" (%s): no script handles it. The scripts handle no Script node.", node, m->name);
    shs_log(m, lua_tostring(L, -1));
    lua_settop(L, top);
}

static int push_kill_event(lua_State *L, void *raw)
{
    const sh_script_event *ev = (const sh_script_event *)raw;
    sh_script_push_entity(L, ev->self);
    lua_createtable(L, 0, 5);
    if (ev->other) {
        sh_script_push_entity(L, ev->other);
        lua_setfield(L, -2, "attacker");
    }
    if (ev->third) {
        sh_script_push_entity(L, ev->third);
        lua_setfield(L, -2, "inflictor");
    }
    if (ev->text && ev->text[0]) {
        lua_pushstring(L, ev->text);
        lua_setfield(L, -2, "damage");
    }
    lua_pushinteger(L, (lua_Integer)ev->extra[0]);
    lua_setfield(L, -2, "damage_types");
    if (ev->flags & SH_SCRIPT_EVF_VEC) {
        push_vec3(L, ev->vec);
        lua_setfield(L, -2, "pos");
    }
    return 2;
}

static int push_proj_impact_event(lua_State *L, void *raw)
{
    const sh_script_event *ev = (const sh_script_event *)raw;
    sh_script_push_entity(L, ev->self);
    lua_createtable(L, 0, 8);
    if (ev->text && ev->text[0]) {
        lua_pushstring(L, ev->text);
        lua_setfield(L, -2, "decl");
    }
    if (ev->other) {
        sh_script_push_entity(L, ev->other);
        lua_setfield(L, -2, "owner");
    }
    if (ev->third) {
        sh_script_push_entity(L, ev->third);
        lua_setfield(L, -2, "victim");
    }
    if (ev->flags & SH_SCRIPT_EVF_VEC) {
        push_vec3(L, ev->vec);
        lua_setfield(L, -2, "point");
        push_vec3(L, ev->vec + 3);
        lua_setfield(L, -2, "normal");
    }
    lua_pushinteger(L, (lua_Integer)ev->extra[0]);
    lua_setfield(L, -2, "body_id");
    lua_pushinteger(L, (lua_Integer)ev->extra[1]);
    lua_setfield(L, -2, "surface_type");
    lua_pushinteger(L, (lua_Integer)ev->extra[2]);
    lua_setfield(L, -2, "model_feature");
    return 2;
}

/* Job: deliver one queued record. */
static int job_event(lua_State *L)
{
    const sh_script_event *ev = (const sh_script_event *)lua_touserdata(L, 1);
    shs_mod *m = shs_mod_of(L);
    int base = lua_gettop(L), at;
    if (ev->kind == SH_SCRIPT_EV_INPUT) {
        const char *node = push_lower(L, ev->text);
        sh_script_push_entity(L, ev->self);
        sh_script_push_entity(L, ev->other);
        at = lua_gettop(L) - 1;
        if (push_handlers(L, "input", node)) call_list(L, lua_gettop(L), at, 2);
        else { lua_pop(L, 1); input_missed(L, m, node); }
        lua_settop(L, base);
        return 0;
    }
    if (ev->kind == SH_SCRIPT_EV_SIGNAL) {
        const char *event = push_lower(L, ev->text);
        sh_script_push_entity(L, ev->self);
        sh_script_push_entity(L, ev->other);
        at = lua_gettop(L) - 1;
        if (push_handlers(L, "signal", event)) call_list(L, lua_gettop(L), at, 2);
        lua_settop(L, base);
        return 0;
    }
    if (ev->kind == SH_SCRIPT_EV_KILL) {
        shs_hook_req rq = { SH_SCRIPT_HOOK_KILL, SH_API_COMPOSE_NOTIFY, push_kill_event, NULL, (void *)ev, 0 };
        dispatch_hooks_on_state(L, &rq);
        lua_settop(L, base);
        return 0;
    }
    if (ev->kind == SH_SCRIPT_EV_PROJ_IMPACT) {
        shs_hook_req rq = { SH_SCRIPT_HOOK_PROJECTILE_IMPACT, SH_API_COMPOSE_NOTIFY, push_proj_impact_event, NULL, (void *)ev, 0 };
        dispatch_hooks_on_state(L, &rq);
        lua_settop(L, base);
        return 0;
    }
    {
        int i = find_ent(m, ev->self);
        char *chain;
        if (i < 0) return 0;                       /* not driven, or removed before delivery */
        chain = _strdup(m->ents[i].chain);
        if (!chain) return luaL_error(L, "not enough memory");
        sh_script_push_entity(L, ev->self);
        at = lua_gettop(L);
        if (ev->kind == SH_SCRIPT_EV_DAMAGE || ev->kind == SH_SCRIPT_EV_DEATH) {
            push_hit(L, ev, ev->other);
            call_chain(L, ev->kind == SH_SCRIPT_EV_DAMAGE ? "damage" : "death", chain, at, 2);
        } else if (ev->kind == SH_SCRIPT_EV_HIT) {
            sh_script_push_entity(L, ev->other);
            push_hit(L, ev, ev->self);
            call_chain(L, "hit", chain, at, 3);
        } else if (ev->kind == SH_SCRIPT_EV_ANIM) {
            const char *notify = push_lower(L, ev->text), *colon;
            const char *command;
            int self_at;
            call_chain_keyed(L, "animation", chain, notify, at, 1);
            /* a frame event: "<command>:<args>", the command matched without case */
            colon = strchr(notify, ':');
            lua_pushlstring(L, notify, colon ? (size_t)(colon - notify) : strlen(notify));
            command = lua_tostring(L, -1);
            if (command[0]) {
                lua_pushvalue(L, at);                  /* self and the arguments, side by side */
                self_at = lua_gettop(L);
                push_frame_args(L, ev->text);
                call_chain_keyed(L, "frame_event", chain, command, self_at, 2);
            }
        } else if (ev->kind == SH_SCRIPT_EV_WOUND) {
            lua_pushstring(L, ev->text);
            call_chain(L, "wound", chain, at, 2);
        } else if (ev->kind == SH_SCRIPT_EV_PAIN) {
            lua_pushstring(L, ev->text);
            if (ev->text2 && ev->text2[0]) lua_pushstring(L, ev->text2); else lua_pushnil(L);
            sh_script_push_entity(L, ev->other);
            call_chain(L, "pain", chain, at, 4);
        } else if (ev->kind == SH_SCRIPT_EV_PROJECTILE) {
            sh_script_push_entity(L, ev->other);
            lua_pushstring(L, ev->text);
            if (ev->flags & SH_SCRIPT_EVF_VEC) { push_vec3(L, ev->vec); push_vec3(L, ev->vec + 3); }
            else { lua_pushnil(L); lua_pushnil(L); }
            call_chain(L, "projectile", chain, at, 5);
        }
        free(chain);
        lua_settop(L, base);
        return 0;
    }
}

typedef struct { uint64_t handle; const char *chain; } shs_ent_job;

/* Job: an entity the handle table reported spawned and the mod binds. */
static int job_spawn(lua_State *L)
{
    shs_ent_job *j = (shs_ent_job *)lua_touserdata(L, 1);
    shs_mod *m = shs_mod_of(L);
    int base = lua_gettop(L);
    if (find_ent(m, j->handle) >= 0) return 0;
    if (m->nents == m->cents) {
        int c = m->cents ? m->cents * 2 : 32;
        shs_ent *p = (shs_ent *)realloc(m->ents, (size_t)c * sizeof *p);
        if (!p) return luaL_error(L, "not enough memory");
        m->ents = p;
        m->cents = c;
    }
    m->ents[m->nents].handle = j->handle;
    m->ents[m->nents].chain = _strdup(j->chain);
    if (!m->ents[m->nents].chain) return luaL_error(L, "not enough memory");
    m->nents++;
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_LIVE);
    sh_script_push_entity(L, j->handle);
    lua_rawseti(L, -2, (lua_Integer)j->handle);
    sh_script_push_entity(L, j->handle);
    call_chain(L, "spawn", j->chain, lua_gettop(L), 1);
    lua_settop(L, base);
    return 0;
}

/* Job: think(self, dt) for one entity. */
static int job_think(lua_State *L)
{
    shs_ent_job *j = (shs_ent_job *)lua_touserdata(L, 1);
    sh_script_push_entity(L, j->handle);
    lua_pushnumber(L, g_dt);
    call_chain(L, "think", j->chain, lua_gettop(L) - 1, 2);
    return 0;
}

/* Job: remove(self) for an entity that is gone. */
static int job_remove(lua_State *L)
{
    shs_ent_job *j = (shs_ent_job *)lua_touserdata(L, 1);
    mark_dead(L, j->handle);
    sh_script_push_entity(L, j->handle);
    call_chain(L, "remove", j->chain, lua_gettop(L), 1);
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_LIVE);
    lua_pushnil(L);
    lua_rawseti(L, -2, (lua_Integer)j->handle);
    return 0;
}

static void spawn_one(shs_mod *m, sh_script_handle h)
{
    char *chain;
    shs_ent_job j;
    int n = sh_script_handle_names(h, NULL, 0);
    if (n <= 0 || !(chain = (char *)malloc((size_t)n + 1))) return;
    sh_script_handle_names(h, chain, (size_t)n + 1);   /* the chain whole */
    lower(chain);
    if (chain_bound(m, chain)) {                   /* else none of its names is bound: not driven */
        j.handle = h;
        j.chain = chain;
        run_job(m, job_spawn, &j);
    }
    free(chain);
}

static void remove_one(shs_mod *m, sh_script_handle h)
{
    shs_ent_job j;
    char *chain;
    int i = find_ent(m, h);
    if (i < 0) return;
    chain = m->ents[i].chain;
    j.handle = h;
    j.chain = chain;
    if (!run_job(m, job_remove, &j)) return;      /* the mod stopped: its table is gone */
    i = find_ent(m, h);
    if (i < 0) return;
    memmove(&m->ents[i], &m->ents[i + 1], (size_t)(m->nents - i - 1) * sizeof m->ents[0]);
    m->nents--;
    free(chain);
}

/* A handle the handle table released (a removed entity, or a gone player, attacker or projectile): every state
 * drops its object for it. A script still holding the object keeps it, and its calls answer nil. */
static void forget_object(sh_script_handle h, const shs_mod *keep)
{
    int i;
    for (i = 0; i < g_nmods; i++) {
        lua_State *L = g_modv[i]->L;
        if (g_modv[i] == keep || !g_modv[i]->in_map || g_modv[i]->status != SH_SCRIPT_RUNNING || !L) continue;
        lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_ENTS);
        lua_pushnil(L);
        lua_rawseti(L, -2, (lua_Integer)h);
        lua_pop(L, 1);
    }
}

#define SPAWN_FNS 4
static void (*g_spawn_fns[SPAWN_FNS])(void *ent);

void sh_script_api_on_spawn(void (*fn)(void *ent))
{
    int i;
    for (i = 0; i < SPAWN_FNS; i++) {
        if (g_spawn_fns[i] == fn) return;
        if (!g_spawn_fns[i]) { g_spawn_fns[i] = fn; return; }
    }
}

static void spawned(sh_script_handle h)
{
    void *ent = sh_script_handle_entity(h);
    int i;
    if (!ent) return;
    for (i = 0; i < SPAWN_FNS; i++) if (g_spawn_fns[i]) g_spawn_fns[i](ent);
}

/* The handle table's spawns and removals since the last frame. */
static void deliver_changes(void)
{
    enum { BATCH = 128 };
    sh_script_handle_change ch[BATCH];
    int n, i;
    do {
        n = sh_script_handles_sweep(ch, BATCH);
        for (i = 0; i < n; i++) {
            shs_mod *m;
            m = ch[i].kind == SH_SCRIPT_HANDLE_GONE ? NULL : mod_by_hook(ch[i].mod);
            if (m && m->status == SH_SCRIPT_RUNNING && m->L) {
                if (ch[i].kind == SH_SCRIPT_HANDLE_SPAWNED) {
                    spawned(ch[i].handle);
                    spawn_one(m, ch[i].handle);
                }
                else if (sh_script_queue_has_death(m->hook, ch[i].handle) &&
                         sh_script_queue_post(m->hook, SH_SCRIPT_EV_REMOVED, ch[i].handle, 0, 0, 0, NULL, NULL) == 1) {
                    /* Keep the owning mod's bindings and userdata until its preceding events have run. */
                    forget_object(ch[i].handle, m);
                    continue;
                }
                else remove_one(m, ch[i].handle);
                if (g_end_pending) return;
            }
            if (ch[i].kind != SH_SCRIPT_HANDLE_SPAWNED) forget_object(ch[i].handle, NULL);
        }
    } while (n == BATCH);
}

/* Deliver what is queued; 0 when the mod stopped. */
static int drain(shs_mod *m)
{
    int n = m->hook >= 0 ? sh_script_queue_pending(m->hook) : 0, k;
    sh_script_event ev;
    for (k = 0; k < n; k++) {
        int ran;
        if (sh_script_queue_drain(m->hook, &ev, 1) != 1) break;
        if (ev.kind == SH_SCRIPT_EV_REMOVED) {
            remove_one(m, ev.self);
            forget_object(ev.self, NULL);
            ran = m->status == SH_SCRIPT_RUNNING;
        } else ran = run_job(m, job_event, &ev);
        sh_script_event_release(&ev);
        if (!ran || g_end_pending) return 0;
    }
    return 1;
}

static int queued(shs_mod *m)
{
    return m->hook >= 0 && sh_script_queue_pending(m->hook) > 0;
}

static void report_drops(shs_mod *m)
{
    char line[200];
    int first = 0;
    long n = m->hook >= 0 ? sh_script_queue_take_dropped(m->hook, &first) : 0;
    if (!n || !first) return;
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "Some game events were not given to this mod's scripts because there was not enough memory to hold them.");
    line[sizeof line - 1] = 0;
    shs_log(m, line);
}

static void tick_mod(shs_mod *m)
{
    int i, pass;
    report_drops(m);
    if (!drain(m)) return;
    for (i = 0; i < m->nents; i++) {
        shs_ent_job j;
        j.handle = m->ents[i].handle;
        j.chain = m->ents[i].chain;
#ifdef SH_DIAG
        /* a demon a development listener holds takes no think (diag_status.h) */
        if (sh_diag_hold_entity && sh_script_handle_entity((sh_script_handle)j.handle) == sh_diag_hold_entity) continue;
#endif
        if (!run_job(m, job_think, &j)) return;
        if (g_end_pending) return;
    }
    shs_timers_run(m);
    if (m->status != SH_SCRIPT_RUNNING || g_end_pending) return;
    for (pass = 1; pass < SH_SCRIPT_PASSES && queued(m); pass++)
        if (!drain(m)) return;
}

void sh_script_tick(double now, double dt)
{
    int i;
    if (!enter_run()) return;
    InterlockedExchange(&g_script_tid, (LONG)GetCurrentThreadId());
    sh_script_queue_set_drain_thread(GetCurrentThreadId());
    g_now = now;
    g_dt = dt;
    if (!g_started) start_all();
    if (!g_end_pending) deliver_changes();
    for (i = 0; i < g_nmods && !g_end_pending; i++)
        if ((*g_modv[i]).in_map && (*g_modv[i]).status == SH_SCRIPT_RUNNING && (*g_modv[i]).L) tick_mod(&(*g_modv[i]));
    leave_run();
    if (!g_end_pending) {
        for (i = 0; i < g_ntickers; i++) g_tickers[i]();
    }
}

int sh_script_fsm_call(const char *salt, sh_script_fsm_request *rq)
{
    shs_mod *m = NULL;
    int i, ok = 0;
    if (!salt || !rq || !rq->name || rq->kind < 0 || rq->kind >= SH_FSM_KINDS) return 0;
    /* A script call that made the engine ask this class: Lua cannot be entered again. */
    if (!enter_run()) return 0;
    for (i = 0; i < g_nmods; i++) {
        shs_mod *c = &(*g_modv[i]);
        if (c->in_map && c->status == SH_SCRIPT_RUNNING && c->L && !_stricmp(c->salt, salt)) { m = c; break; }
    }
    if (m) ok = run_job(m, fsm_job, rq);
    leave_run();
    return ok && rq->found;
}

int shs_run_job(shs_mod *m, lua_CFunction job, void *ud) { return run_job(m, job, ud); }
void shs_call_handler(lua_State *L, int nargs) { call_handler(L, nargs); }

/* ------------------------------------------------------------ queries */

int sh_script_status(const char *salt)
{
    int i, st = SH_SCRIPT_NONE;
    if (!salt) return st;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++) if ((*g_modv[i]).salt[0] && _stricmp((*g_modv[i]).salt, salt) == 0) st = (*g_modv[i]).status;
    ReleaseSRWLockShared(&g_lock);
    return st;
}

char *sh_script_stop_line_dup(const char *salt)
{
    int i;
    char *line = NULL;
    if (!salt) return NULL;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++)
        if ((*g_modv[i]).salt[0] && _stricmp((*g_modv[i]).salt, salt) == 0 && (*g_modv[i]).stop_line) {
            free(line);
            line = _strdup((*g_modv[i]).stop_line);
        }
    ReleaseSRWLockShared(&g_lock);
    return line;
}

int sh_script_log_read(const char *salt, sh_script_line_fn fn, void *context)
{
    int i, k, n = 0;
    if (!salt) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++)
        if ((*g_modv[i]).salt[0] && _stricmp((*g_modv[i]).salt, salt) == 0 && (*g_modv[i]).log) {
            for (k = 0; k < (*g_modv[i]).nlog; k++) { if (fn) fn(context, (*g_modv[i]).log[k]); n++; }
        }
    ReleaseSRWLockShared(&g_lock);
    return n;
}

int sh_script_mods(sh_script_mod_fn fn, void *context)
{
    int i, n = 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++)
        if ((*g_modv[i]).salt[0] && ((*g_modv[i]).log || (*g_modv[i]).status != SH_SCRIPT_NONE || (*g_modv[i]).prepared)) {
            if (fn) fn(context, (*g_modv[i]).salt, (*g_modv[i]).name);
            n++;
        }
    ReleaseSRWLockShared(&g_lock);
    return n;
}

size_t sh_script_bytes_in_use(void)
{
    size_t total = 0;
    int i, k;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods; i++) {
        shs_mod *m = &(*g_modv[i]);
        total += m->mem;
        total += (size_t)m->cents * sizeof *m->ents + (size_t)m->cbinds * sizeof *m->binds +
                 (size_t)m->ctimers * sizeof *m->timers + (size_t)m->nfiles * sizeof *m->files;
        for (k = 0; k < m->nents; k++) total += strlen(m->ents[k].chain) + 1;
    }
    ReleaseSRWLockShared(&g_lock);
    return total;
}

void sh_script_mod_info_free(sh_script_mod_info *info)
{
    if (!info) return;
    free(info->name);
    info->name = NULL;
}

int sh_script_mod_info_get(const char *salt, sh_script_mod_info *out)
{
    int i, found = 0;
    if (out) memset(out, 0, sizeof *out);
    if (!salt || !out) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nmods && !found; i++) {
        const shs_mod *m = &(*g_modv[i]);
        if (!m->salt[0] || _stricmp(m->salt, salt) != 0) continue;
        if (!m->log && m->status == SH_SCRIPT_NONE && !m->prepared) continue;
        copyz(out->salt, sizeof out->salt, m->salt);
        out->name = _strdup(m->name);
        out->status = m->status;
        out->waiting = m->prepared && !m->L;
        out->files = m->files_found;
        out->files_run = m->files_run;
        out->handlers = m->handlers;
        out->entities = m->nents;
        out->log_lines = m->nlog;
        out->stopped_line = m->stop_line != NULL;
        found = 1;
    }
    ReleaseSRWLockShared(&g_lock);
    return found;
}

/* Every .lua the build carries under scripts/, lib/ included. */
static void list_all_cb(void *ctx, const char *relpath)
{
    shs_list *l = (shs_list *)ctx;
    size_t n = relpath ? strlen(relpath) : 0;
    l->total++;
    if (n < 5 || _stricmp(relpath + n - 4, ".lua") != 0) return;
    list_keep(l, relpath);
}

static void check_line(sh_script_line_fn fn, void *context, const char *mod, const char *file, int line,
                       const char *what, const char *todo)
{
    char *text;
    size_t cap;
    if (!fn) return;
    cap = strlen(mod) + strlen(file) + strlen(what) + (todo ? strlen(todo) : 0) + 48;
    if (!(text = (char *)malloc(cap))) return;
    if (line > 0)
        _snprintf_s(text, cap, _TRUNCATE, "%s, %s line %d: %s.%s%s%s", mod, file, line, what,
                    todo && todo[0] ? " " : "", todo ? todo : "", todo && todo[0] ? "." : "");
    else
        _snprintf_s(text, cap, _TRUNCATE, "%s, %s: %s.%s%s%s", mod, file, what,
                    todo && todo[0] ? " " : "", todo ? todo : "", todo && todo[0] ? "." : "");
    fn(context, text);
    free(text);
}

int sh_script_check_files(const char *salt, const char *name, const sh_script_source *source,
                          sh_script_line_fn fn, void *context)
{
    shs_list files;
    shs_mod *tmp;
    lua_State *L;
    int i, ok = 0, n;
    const char *mod = name && name[0] ? name : (salt ? salt : "");
    if (!salt || !source || !source->list || !source->read) return -1;
    memset(&files, 0, sizeof files);
    n = source->list(source->context, salt, list_all_cb, &files);
    if (n < 0) { list_free(&files); return -1; }
    qsort(files.names, (size_t)files.n, sizeof *files.names, name_cmp);
    tmp = (shs_mod *)calloc(1, sizeof *tmp);
    L = tmp ? lua_newstate(shs_alloc, tmp) : NULL;
    if (!L) { free(tmp); list_free(&files); return -1; }
    tmp->stop = -1;
    for (i = 0; i < files.n; i++) {
        char *text = NULL, *chunk, *file;
        size_t len = 0, k;
        long version = 0;
        int line = 1, r, status;
        const char *t;
        if (!(chunk = sh_textf("=scripts\\%s", files.names[i]))) continue;
        for (k = 0; chunk[k]; k++) if (chunk[k] == '/') chunk[k] = '\\';
        file = chunk + 1;
        r = source->read(source->context, salt, files.names[i], &text, &len);
        if (r <= 0) {
            check_line(fn, context, mod, file, 0, "the file could not be read", "Press Refresh in the Mods tab");
            free(chunk);
            continue;
        }
        t = text;
        if (len >= 4 && memcmp(text, "\x1bLua", 4) == 0) {
            check_line(fn, context, mod, file, 0, "the file is compiled Lua, not script text", "Put the .lua source text in the file");
        } else if (!strchr(files.names[i], '/') && !sh_script_api_declared(text, len, &version, &line)) {
            check_line(fn, context, mod, file, line, "the file does not start with \"api = 1\"", "Add \"api = 1\" as its first line");
        } else {
            size_t m = len;
            if (m >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) { t += 3; m -= 3; }
            status = luaL_loadbufferx(L, t, m, chunk, "t");
            if (status == LUA_OK) ok++;
            else {
                char *what = NULL, *todo = NULL, *where = NULL;
                int ln = 0;
                const char *msg = lua_tostring(L, -1);
                const char *rest = sh_script_split_where(msg ? msg : "", &where, &ln);
                sh_script_reason(rest, &what, &todo);
                check_line(fn, context, mod, file, ln, what ? what : "the file does not compile", todo);
                free(what);
                free(todo);
                free(where);
            }
            lua_settop(L, 0);
        }
        if (source->release) source->release(source->context, text);
        free(chunk);
    }
    lua_close(L);
    free(tmp);
    list_free(&files);
    return ok;
}
