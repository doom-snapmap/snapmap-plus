/* script_lib_base.c -- the libraries a mod script sees, timers and coroutines, require, print and warn
 * (script_runtime.h has the list). pcall, xpcall and the coroutine calls are wrapped so a runtime stop cannot be
 * caught, and setmetatable refuses "__gc" because Lua runs finalizers with hooks off. */
#include "script_internal.h"
#include "script_sdk.h"
#include "script_reason.h"
#include "../../third_party/lua/lualib.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The API guard inside a protected call: Lua's "attempt to call a nil value
 * (global 'x')" for a global that is still not set is a call to a name that
 * does not exist. */
static int called_unknown_global(lua_State *L, const char *msg, char *name, size_t cap)
{
    static const char key[] = "attempt to call a nil value (global '";
    const char *at = msg ? strstr(msg, key) : NULL, *end;
    size_t n;
    if (!at) return 0;
    at += sizeof key - 1;
    end = strchr(at, '\'');
    if (!end || end[1] != ')' || end[2]) return 0;
    n = (size_t)(end - at);
    if (!n || n >= cap) return 0;
    memcpy(name, at, n);
    name[n] = 0;
    lua_pushglobaltable(L);
    lua_pushstring(L, name);
    n = (size_t)lua_rawget(L, -2);
    lua_pop(L, 2);
    return n == LUA_TNIL;
}

/* After the wrapped call: a stop the runtime decided goes on up; a memory error the script caught becomes the
 * memory stop. Results start at 1. */
static int guard_k(lua_State *L, int status, lua_KContext ctx)
{
    shs_mod *m = shs_mod_of(L);
    char name[96];
    (void)status;
    (void)ctx;
    if (m->stop >= 0) return shs_raise_stop(L, 1);
    if (lua_gettop(L) >= 2 && lua_type(L, 1) == LUA_TBOOLEAN && !lua_toboolean(L, 1) &&
        lua_type(L, 2) == LUA_TSTRING && strcmp(lua_tostring(L, 2), "not enough memory") == 0) {
        m->stop = SH_SCRIPT_STOP_MEMORY;
        return shs_raise_stop(L, 1);
    }
    if (lua_gettop(L) >= 2 && lua_type(L, 1) == LUA_TBOOLEAN && !lua_toboolean(L, 1) &&
        lua_type(L, 2) == LUA_TSTRING && called_unknown_global(L, lua_tostring(L, 2), name, sizeof name))
        return shs_stop_unknown_call(L, SH_SCRIPT_STOP_UNKNOWN_CALL, name, 1);
    return lua_gettop(L);
}

/* pcall, xpcall, coroutine.resume, coroutine.close: the original is upvalue 1. lua_callk keeps a yield inside a
 * pcall'd function working; a pcall handed a global that is not set is a call to a name that does not exist, and the
 * API guard stops the mod. */
static int guard(lua_State *L)
{
    int n = lua_gettop(L);
    const char *missing;
    if (n >= 1 && lua_isnil(L, 1) && (missing = shs_missing_global_here(L, 1)) != NULL)
        return shs_stop_unknown_call(L, SH_SCRIPT_STOP_UNKNOWN_CALL, missing, 1);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_callk(L, n, LUA_MULTRET, 0, guard_k);
    return guard_k(L, LUA_OK, 0);
}

/* xpcall's message handler, upvalue 1 the script's. A stop raised by the count hook reaches the handler with hooks
 * still off, so after a stop the script's handler is not run. */
static int xpcall_handler(lua_State *L)
{
    if (shs_mod_of(L)->stop >= 0) return 1;
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

/* xpcall(f, handler, ...): the handler wrapped, then as guard. */
static int sb_xpcall(lua_State *L)
{
    int n;
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    lua_pushcclosure(L, xpcall_handler, 1);
    lua_replace(L, 2);
    n = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_callk(L, n, LUA_MULTRET, 0, guard_k);
    return guard_k(L, LUA_OK, 0);
}

static int sb_setmetatable(lua_State *L)
{
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushstring(L, "__gc");
        if (lua_rawget(L, 2) != LUA_TNIL)
            return sh_script_refuse(L, "\"setmetatable\" cannot take a metatable with \"__gc\": scripts cannot run code when a value is freed");
        lua_pop(L, 1);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

static int sb_collectgarbage(lua_State *L)
{
    const char *opt = luaL_optstring(L, 1, "collect");
    if (strcmp(opt, "count") != 0)
        return sh_script_refuse(L, "\"collectgarbage\" only answers \"count\" here; the game collects memory itself");
    lua_pushnumber(L, (lua_Number)lua_gc(L, LUA_GCCOUNT, 0) + (lua_Number)lua_gc(L, LUA_GCCOUNTB, 0) / 1024.0);
    return 1;
}

/* The arguments joined with tabs, pushed as one string (any length). */
static const char *join_args(lua_State *L)
{
    int n = lua_gettop(L), i;
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    return lua_tostring(L, -1);
}

static int sb_print(lua_State *L)
{
    shs_log(shs_mod_of(L), join_args(L));
    return 0;
}

static int sb_warn(lua_State *L)
{
    char *file = NULL;
    int ln = 0, at;
    join_args(L);
    at = lua_gettop(L);
    sh_script_where_line(L, 1, &file, &ln);
    if (file && ln) lua_pushfstring(L, "Warning: %s line %d: %s", file, ln, lua_tostring(L, at));
    else lua_pushfstring(L, "Warning: %s", lua_tostring(L, at));
    free(file);
    shs_log(shs_mod_of(L), lua_tostring(L, -1));
    return 0;
}

/* Lua's own warnings (lua_warning from the core), pieces joined. */
static void core_warn(void *ud, const char *msg, int tocont)
{
    static char *buf;
    static size_t used;
    shs_mod *m = (shs_mod *)ud;
    size_t l = strlen(msg);
    char *grown;
    if (!used && msg[0] == '@') return;          /* control messages */
    grown = (char *)realloc(buf, used + l + 10);
    if (!grown) { free(buf); buf = NULL; used = 0; return; }
    buf = grown;
    if (!used) { memcpy(buf, "Warning: ", 9); used = 9; }
    memcpy(buf + used, msg, l);
    used += l;
    buf[used] = 0;
    if (tocont) return;
    shs_log(m, buf);
    used = 0;
}

/* find, match, gmatch, gsub: upvalue 1 the original, 2 its name. */
static int sb_pattern(lua_State *L)
{
    int n;
    luaL_checkstring(L, 1);
    luaL_checkstring(L, 2);
    shs_check_clock(L);
    n = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, n, LUA_MULTRET);
    return lua_gettop(L);
}

/* table.sort, move, insert, remove, concat and utf8.len, offset: upvalue 1
 * the original, 2 which kind (kept for the wrapper's registration). */
#define CH_SORT 1
#define CH_MOVE 2
#define CH_SHIFT 3
#define CH_CONCAT 4
#define CH_SCAN 5
static int sb_charged(lua_State *L)
{
    int n;
    shs_check_clock(L);
    n = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, n, LUA_MULTRET);
    return lua_gettop(L);
}

/* Replace t[name] (t at -1) by `fn` with the original as upvalue 1 and
 * `extra` (a pushed value, or none when has_extra is 0) as upvalue 2. */
static void wrap(lua_State *L, const char *name, lua_CFunction fn, int extra_kind, lua_Integer extra_int, const char *extra_str)
{
    int nup = 1;
    lua_getfield(L, -1, name);
    if (extra_kind == 1) { lua_pushinteger(L, extra_int); nup = 2; }
    else if (extra_kind == 2) { lua_pushstring(L, extra_str); nup = 2; }
    lua_pushcclosure(L, fn, nup);
    lua_setfield(L, -2, name);
}

static int sb_now(lua_State *L)
{
    lua_pushnumber(L, shs_now());
    return 1;
}

static int sb_clock(lua_State *L)
{
    lua_pushnumber(L, shs_clock(shs_mod_of(L)));
    return 1;
}

static const char *g_renderer, *g_build;
static const char *(*g_language)(void);
static char *(*g_label)(const char *);

void sh_script_set_platform(const char *renderer, const char *build, const char *(*language)(void),
                            char *(*label)(const char *))
{
    g_renderer = renderer;
    g_build = build;
    g_language = language;
    g_label = label;
}

#define PLATFORM_MT "snapmap-plus.platform"
static int platform_write(lua_State *L)
{
    return sh_script_refuse(L, "platform information is read-only");
}

static int sb_rawset(lua_State *L)
{
    if (lua_istable(L, 1) && lua_getmetatable(L, 1)) {
        luaL_getmetatable(L, PLATFORM_MT);
        if (lua_rawequal(L, -1, -2)) return platform_write(L);
        lua_pop(L, 2);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

static int platform_next(lua_State *L)
{
    lua_settop(L, 2);
    return lua_next(L, lua_upvalueindex(1)) ? 2 : 0;
}

static int platform_pairs(lua_State *L)
{
    /* Do not return the backing table as the iterator state. */
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushcclosure(L, platform_next, 1);
    return 1;
}

static int sb_platform(lua_State *L)
{
    if (!g_renderer || !g_build || !g_language)
        return sh_script_refuse(L, "platform information is unavailable in this session");
    lua_newtable(L);
    if (luaL_newmetatable(L, PLATFORM_MT)) {
        lua_createtable(L, 0, 3);
        lua_pushstring(L, g_renderer); lua_setfield(L, -2, "renderer");
        lua_pushstring(L, g_build); lua_setfield(L, -2, "build");
        lua_pushstring(L, g_language()); lua_setfield(L, -2, "language");
        lua_pushvalue(L, -1);
        lua_pushcclosure(L, platform_pairs, 1);
        lua_setfield(L, -3, "__pairs");
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, platform_write); lua_setfield(L, -2, "__newindex");
        lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    }
    lua_setmetatable(L, -2);
    return 1;
}

/* A Lua allocation may fail even after the serving layer has returned a
 * complete file. Release its copy on both normal and exceptional returns. */
typedef struct base_bytes {
    const sh_script_source *source;
    char *data;
} base_bytes;

static int release_bytes(lua_State *L)
{
    base_bytes *b = (base_bytes *)lua_touserdata(L, 1);
    if (b->source) {
        if (b->data && b->source->release) b->source->release(b->source->context, b->data);
    } else free(b->data);
    return 0;
}

static base_bytes *hold_bytes(lua_State *L, const sh_script_source *source)
{
    base_bytes *b = (base_bytes *)lua_newuserdatauv(L, sizeof *b, 0);
    b->source = source;
    b->data = NULL;
    if (luaL_newmetatable(L, "snapmap-plus.bytes")) {
        lua_pushcfunction(L, release_bytes);
        lua_setfield(L, -2, "__close");
    }
    lua_setmetatable(L, -2);
    lua_toclose(L, -1);
    return b;
}

static int sb_text(lua_State *L)
{
    size_t n;
    const char *key = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    base_bytes *b;
    if (!key || n <= 5 || strlen(key) != n || _strnicmp(key, "#str_", 5))
        return sh_script_refuse(L, "text needs a #str_ key");
    b = hold_bytes(L, NULL);
    if (g_label) {
        b->data = g_label(key);
        if (!b->data) b->data = g_label(lua_pushfstring(L, "#str_%s_%s", sh_script_salt(L), key + 5));
    }
    lua_pushstring(L, b->data);
    return 1;
}

static int package_path(const char *path, size_t n)
{
    const char *p;
    if (!path || !n || strlen(path) != n || strstr(path, "..") || !_strnicmp(path, "mods/", 5)) return 0;
    for (p = path; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '/' && (p == path || p[-1] == '/' || p[-1] == '.' || p[-1] == ' ')) return 0;
        if (c < 32 || c == 127 || strchr("\\:*?\"<>|", c)) return 0;
    }
    return p[-1] != '/' && p[-1] != '.' && p[-1] != ' ';
}

static int sb_read_data(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    const sh_script_source *s = m->source;
    size_t n = 0, len = 0;
    const char *path = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    base_bytes *b;
    int result = 0;
    if (!package_path(path, n))
        return sh_script_refuse(L, "read_data needs a relative path within this mod, using / between folders");
    b = hold_bytes(L, s);
    if (s && !_strnicmp(path, "scripts/", 8) && s->read)
        result = s->read(s->context, m->salt, path + 8, &b->data, &len);
    if (!result && s && s->read_data)
        result = s->read_data(s->context, m->salt, path, &b->data, &len);
    if (result < 0) return sh_script_refuse(L, "read_data could not read the built file %s", path);
    if (result && b->data) lua_pushlstring(L, b->data, len);
    else lua_pushnil(L);
    return 1;
}

static int game_tostring(lua_State *L)
{
    lua_getiuservalue(L, 1, 1);
    return 1;
}

static int sb_native(lua_State *L)
{
    size_t n, i;
    const char *s = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    if (!s || !n)
        return sh_script_refuse(L, "\"native\" needs the name of one of DOOM's decls, as native(\"fx/impacts/rocket\")");
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.' || c == '/' || c == '\\'))
            return sh_script_refuse(L, "\"native\" was given \"%s\", which is not a usable name", s);
    }
    lua_newuserdatauv(L, 1, 1);
    lua_pushvalue(L, 1);
    lua_setiuservalue(L, -2, 1);
    luaL_setmetatable(L, SHS_MT_GAME);
    return 1;
}

/* uses("<prefix>") is for the build, which reads it from the script's text (modbundle.h SH_MB_SCRIPT_USES); the
 * call itself does nothing. */
static int sb_uses(lua_State *L)
{
    (void)L;
    return 0;
}

/* owns("<name>") is for the build likewise (modbundle.h SH_MB_SCRIPT_OWNS): the script belongs to that object. */
static int sb_owns(lua_State *L)
{
    (void)L;
    return 0;
}

const sh_script_sdk_lib *sh_script_sdk_find(const char *name)
{
    const sh_script_sdk_lib *lib;
    if (!name) return NULL;
    for (lib = SH_SCRIPT_SDK_LIBS; lib->name; lib++)
        if (!strcmp(lib->name, name)) return lib;
    return NULL;
}

static int sb_require(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    size_t n, i;
    const char *name = lua_type(L, 1) == LUA_TSTRING ? lua_tolstring(L, 1, &n) : NULL;
    char *rel;
    int status;
    if (name && n == 7 && !memcmp(name, "sdk.hud", 7)) {
        lua_pushliteral(L, "hud");
        lua_replace(L, 1);
        name = lua_tolstring(L, 1, &n);
    }
    if (!name || !n)
        return sh_script_refuse(L, "\"require\" needs the name of a file in scripts\\lib, as require(\"fsm\") for scripts\\lib\\fsm.lua");
    for (i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return sh_script_refuse(L, "\"require\" was given \"%s\"; use the file's name in scripts\\lib without folders or \".lua\"", name);
    }
    lua_settop(L, 1);
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_LOADED);             /* 2 */
    lua_pushvalue(L, 1);
    if (lua_rawget(L, 2) != LUA_TNIL) {
        if (lua_type(L, -1) == LUA_TLIGHTUSERDATA)
            return sh_script_refuse(L, "\"%s\" was required while it was still loading; two files in scripts\\lib require each other", name);
        return 1;
    }
    lua_pop(L, 1);
    lua_pushvalue(L, 1);
    lua_pushlightuserdata(L, (void *)m);
    lua_rawset(L, 2);                                               /* loading */
    lua_pushfstring(L, "lib/%s.lua", name);   /* held on the stack while it loads */
    rel = (char *)lua_tostring(L, -1);
    status = shs_load_file(L, m, rel);
    lua_remove(L, -2);
    if (status == LUA_ERRFILE) {
        /* Not a file of this mod: one of the SDK's libraries Snapmap+ ships (script_sdk.h). */
        const char *msg = lua_tostring(L, -1);
        const sh_script_sdk_lib *lib = msg && strstr(msg, "is not in this mod") ? sh_script_sdk_find(name) : NULL;
        if (lib) {
            lua_pop(L, 1);
            lua_pushfstring(L, "=Snapmap+ SDK %s.lua", name);
            status = luaL_loadbufferx(L, lib->text, lib->length, lua_tostring(L, -1), "t");
            lua_remove(L, -2);
        }
    }
    if (status != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        lua_pushvalue(L, 1); lua_pushnil(L); lua_rawset(L, 2);
        if (status == LUA_ERRFILE && msg && strstr(msg, "is not in this mod"))
            return sh_script_refuse(L, "\"require\" found no scripts\\lib\\%s.lua in this mod", name);
        return lua_error(L);
    }
    lua_pushvalue(L, 1);
    status = lua_pcall(L, 1, 1, 0);
    if (status != LUA_OK) {
        if (status == LUA_ERRMEM && m->stop < 0) m->stop = SH_SCRIPT_STOP_MEMORY;
        lua_pushvalue(L, 1); lua_pushnil(L); lua_rawset(L, 2);
        return lua_error(L);
    }
    if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushboolean(L, 1); }
    lua_pushvalue(L, 1);
    lua_pushvalue(L, -2);
    lua_rawset(L, 2);
    return 1;
}

typedef struct { int id; } shs_timer_ud;

static int timer_index(shs_mod *m, int id)
{
    int i;
    for (i = 0; i < m->ntimers; i++) if (m->timers[i].id == id) return i;
    return -1;
}

static void timer_drop(lua_State *L, shs_mod *m, int id)
{
    int i = timer_index(m, id);
    if (i >= 0) {
        memmove(&m->timers[i], &m->timers[i + 1], (size_t)(m->ntimers - i - 1) * sizeof m->timers[0]);
        m->ntimers--;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_TIMERS);
    lua_pushnil(L);
    lua_rawseti(L, -2, id);
    lua_pop(L, 1);
}

static void push_timer(lua_State *L, int id)
{
    shs_timer_ud *t = (shs_timer_ud *)lua_newuserdatauv(L, sizeof *t, 0);
    t->id = id;
    luaL_setmetatable(L, SHS_MT_TIMER);
}

/* Add a timer whose function or coroutine is at `value`; push its handle. */
static void add_timer(lua_State *L, const char *call, int kind, double due, double period, int value)
{
    shs_mod *m = shs_mod_of(L);
    int id;
    (void)call;
    if (m->ntimers == m->ctimers) {
        int c = m->ctimers ? m->ctimers * 2 : 16;
        shs_timer *p = (shs_timer *)realloc(m->timers, (size_t)c * sizeof *p);
        if (!p) luaL_error(L, "not enough memory");
        m->timers = p;
        m->ctimers = c;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_TIMERS);
    id = ++m->next_timer;
    lua_pushvalue(L, value);
    lua_rawseti(L, -2, id);
    lua_pop(L, 1);
    m->timers[m->ntimers].id = id;
    m->timers[m->ntimers].kind = kind;
    m->timers[m->ntimers].due = due;
    m->timers[m->ntimers].period = period;
    m->ntimers++;
    push_timer(L, id);
}

int shs_after(lua_State *L, double seconds, int callback)
{
    add_timer(L, "after", SHS_TIMER_AFTER, shs_now() + seconds, 0, callback);
    return ((shs_timer_ud *)lua_touserdata(L, -1))->id;
}

void shs_cancel_timer(lua_State *L, int id)
{
    if (id) timer_drop(L, shs_mod_of(L), id);
}

static double check_seconds(lua_State *L, int arg, const char *call)
{
    double s;
    if (lua_type(L, arg) != LUA_TNUMBER)
        sh_script_refuse(L, "\"%s\" needs a number of seconds as its first value, got %s", call,
                         lua_isnoneornil(L, arg) ? "nothing" : luaL_typename(L, arg));
    s = (double)lua_tonumber(L, arg);
    if (!(s >= 0) || s > 1e9)
        sh_script_refuse(L, "\"%s\" needs a number of seconds of 0 or more", call);
    return s;
}

static void check_fn(lua_State *L, int arg, const char *call, const char *which)
{
    if (lua_type(L, arg) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"%s\" needs a function as its %s value, got %s", call, which,
                         lua_isnoneornil(L, arg) ? "nothing" : luaL_typename(L, arg));
}

static int sb_after(lua_State *L)
{
    double s = check_seconds(L, 1, "after");
    check_fn(L, 2, "after", "second");
    shs_after(L, s, 2);
    return 1;
}

static int sb_every(lua_State *L)
{
    double s = check_seconds(L, 1, "every");
    check_fn(L, 2, "every", "second");
    add_timer(L, "every", SHS_TIMER_EVERY, shs_now() + s, s, 2);
    return 1;
}

/* How long a coroutine that yielded asked to wait: a number it yielded,
 * else until the next frame. */
static double yielded_wait(lua_State *co, int nres)
{
    if (nres >= 1 && lua_type(co, -nres) == LUA_TNUMBER) {
        double s = (double)lua_tonumber(co, -nres);
        if (s >= 0 && s <= 1e9) return s;
    }
    return 0;
}

/* A coroutine failed: carry its error (and where it was raised) to L. */
static int co_error(lua_State *L, lua_State *co, int status)
{
    shs_mod *m = shs_mod_of(L);
    char *file = NULL;
    int line = 0;
    if (status == LUA_ERRMEM && m->stop < 0) m->stop = SH_SCRIPT_STOP_MEMORY;
    if (m->stop >= 0) {
        /* a stop cannot be caught, so it reaches the message handler: record
         * the coroutine's line, which L's stack does not hold */
        if (!m->err_file) {
            if (lua_isstring(co, -1)) shs_where_msg(m, lua_tostring(co, -1));
            if (!m->err_file) shs_where_from(m, co, 0);
        }
        return shs_raise_stop(L, 1);
    }
    /* an ordinary error may be caught by the script: carry the coroutine's
     * line in the message itself */
    if (lua_type(co, -1) == LUA_TSTRING) sh_script_split_where(lua_tostring(co, -1), &file, &line);
    free(file);
    if (!file && lua_type(co, -1) == LUA_TSTRING) {
        lua_Debug ar;
        int level;
        for (level = 0; lua_getstack(co, level, &ar); level++) {
            if (!lua_getinfo(co, "Sl", &ar)) break;
            if (ar.currentline > 0 && strncmp(ar.short_src, "scripts\\", 8) == 0) {
                lua_pushfstring(L, "%s:%d: %s", ar.short_src, ar.currentline, lua_tostring(co, -1));
                return lua_error(L);
            }
        }
    }
    lua_xmove(co, L, 1);
    return lua_error(L);
}

static int sb_run(lua_State *L)
{
    shs_mod *m = shs_mod_of(L);
    lua_State *co;
    int nres = 0, status;
    check_fn(L, 1, "run", "first");
    lua_settop(L, 1);
    co = lua_newthread(L);                                          /* 2 */
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_RUNS);
    lua_pushvalue(L, 2);
    lua_pushboolean(L, 1);
    lua_rawset(L, -3);
    lua_pop(L, 1);
    lua_pushvalue(L, 1);
    lua_xmove(L, co, 1);
    status = lua_resume(co, L, 0, &nres);
    if (status == LUA_YIELD) {
        double s = yielded_wait(co, nres);
        lua_pop(co, nres);
        add_timer(L, "run", SHS_TIMER_RUN, shs_now() + s, 0, 2);
        return 1;
    }
    if (status != LUA_OK) return co_error(L, co, status);
    lua_pop(co, nres);
    (void)m;
    push_timer(L, 0);
    return 1;
}

static int wait_resumed(lua_State *L, int status, lua_KContext ctx)
{
    (void)status;
    (void)ctx;
    lua_pushboolean(L, 1);
    return 1;
}

static int sb_wait(lua_State *L)
{
    double s = lua_isnoneornil(L, 1) ? 0 : check_seconds(L, 1, "wait");
    int ours;
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_RUNS);
    lua_pushthread(L);
    ours = lua_rawget(L, -2) == LUA_TBOOLEAN;
    lua_pop(L, 2);
    if (!ours || !lua_isyieldable(L))
        return sh_script_refuse(L, "\"wait\" can only be used inside run(function() ... end)");
    lua_pushnumber(L, s);
    return lua_yieldk(L, 1, 0, wait_resumed);
}

static int timer_active(lua_State *L)
{
    shs_timer_ud *t = (shs_timer_ud *)luaL_checkudata(L, 1, SHS_MT_TIMER);
    lua_pushboolean(L, timer_index(shs_mod_of(L), t->id) >= 0);
    return 1;
}

static int timer_cancel(lua_State *L)
{
    shs_timer_ud *t = (shs_timer_ud *)luaL_checkudata(L, 1, SHS_MT_TIMER);
    shs_mod *m = shs_mod_of(L);
    int active = timer_index(m, t->id) >= 0;
    if (active) timer_drop(L, m, t->id);
    lua_pushboolean(L, active);
    return 1;
}

static int timer_tostring(lua_State *L)
{
    lua_pushstring(L, "timer");
    return 1;
}

typedef struct { int id; } shs_fire;

/* Job: fire one due timer or resume one waiting coroutine. */
static int job_timer(lua_State *L)
{
    shs_fire *f = (shs_fire *)lua_touserdata(L, 1);
    shs_mod *m = shs_mod_of(L);
    int i = timer_index(m, f->id);
    shs_timer t;
    if (i < 0) return 0;                            /* cancelled meanwhile */
    t = m->timers[i];
    lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_TIMERS);
    lua_rawgeti(L, -1, t.id);
    if (t.kind == SHS_TIMER_AFTER) {
        timer_drop(L, m, t.id);
        shs_call_handler(L, 0);
    } else if (t.kind == SHS_TIMER_EVERY) {
        double due = t.due + t.period;
        if (due <= shs_now()) due = shs_now() + t.period;
        m->timers[i].due = due;
        shs_call_handler(L, 0);
    } else {
        lua_State *co = lua_tothread(L, -1);
        int nres = 0, status;
        if (!co) { timer_drop(L, m, t.id); return 0; }
        shs_call_reset(m);
        status = lua_resume(co, L, 0, &nres);
        if (status == LUA_YIELD) {
            double s = yielded_wait(co, nres);
            lua_pop(co, nres);
            i = timer_index(m, t.id);
            if (i >= 0) m->timers[i].due = shs_now() + s;
        } else if (status == LUA_OK) {
            lua_pop(co, nres);
            timer_drop(L, m, t.id);
        } else return co_error(L, co, status);
    }
    return 0;
}

static int due_cmp(const void *a, const void *b)
{
    const shs_timer *x = (const shs_timer *)a, *y = (const shs_timer *)b;
    if (x->due < y->due) return -1;
    if (x->due > y->due) return 1;
    return x->id - y->id;
}

void shs_timers_run(shs_mod *m)
{
    shs_timer *due;
    int n = 0, i, limit = m->next_timer;
    double now = shs_now();
    if (!m->ntimers || m->status != SH_SCRIPT_RUNNING) return;
    due = (shs_timer *)malloc((size_t)m->ntimers * sizeof *due);
    if (!due) return;
    for (i = 0; i < m->ntimers; i++)
        if (m->timers[i].due <= now && m->timers[i].id <= limit) due[n++] = m->timers[i];
    qsort(due, (size_t)n, sizeof *due, due_cmp);
    for (i = 0; i < n; i++) {
        shs_fire f;
        f.id = due[i].id;
        if (!shs_run_job(m, job_timer, &f)) break;
    }
    free(due);
}

void shs_timers_free(shs_mod *m)
{
    free(m->timers);
    m->timers = NULL;
    m->ntimers = m->ctimers = 0;
}

void shs_open_libs(lua_State *L, uint64_t seed)
{
    static const luaL_Reg libs[] = {
        { LUA_GNAME, luaopen_base }, { LUA_STRLIBNAME, luaopen_string }, { LUA_TABLIBNAME, luaopen_table },
        { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 }, { LUA_COLIBNAME, luaopen_coroutine },
    };
    static const char *const removed[] = { "dofile", "loadfile", "load", "require", "collectgarbage", "print", "warn" };
    size_t i;
    shs_mod *m = shs_mod_of(L);
    for (i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        luaL_requiref(L, libs[i].name, libs[i].func, 1);
        lua_pop(L, 1);
    }
    lua_setwarnf(L, core_warn, m);

    lua_pushglobaltable(L);
    for (i = 0; i < sizeof removed / sizeof removed[0]; i++) { lua_pushnil(L); lua_setfield(L, -2, removed[i]); }
    wrap(L, "pcall", guard, 0, 0, NULL);
    wrap(L, "xpcall", sb_xpcall, 0, 0, NULL);
    wrap(L, "setmetatable", sb_setmetatable, 0, 0, NULL);
    wrap(L, "rawset", sb_rawset, 0, 0, NULL);
    lua_pushcfunction(L, sb_collectgarbage); lua_setfield(L, -2, "collectgarbage");
    lua_pushcfunction(L, sb_require); lua_setfield(L, -2, "require");
    lua_pop(L, 1);

    /* string: no dump; the pattern functions bounded; the string metatable locked */
    lua_getglobal(L, LUA_STRLIBNAME);
    lua_pushnil(L); lua_setfield(L, -2, "dump");
    wrap(L, "find", sb_pattern, 2, 0, "find");
    wrap(L, "match", sb_pattern, 2, 0, "match");
    wrap(L, "gmatch", sb_pattern, 2, 0, "gmatch");
    wrap(L, "gsub", sb_pattern, 2, 0, "gsub");
    lua_pop(L, 1);
    lua_pushliteral(L, "");
    if (lua_getmetatable(L, -1)) { lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable"); lua_pop(L, 1); }
    lua_pop(L, 1);

    lua_getglobal(L, LUA_TABLIBNAME);
    wrap(L, "sort", sb_charged, 1, CH_SORT, NULL);
    wrap(L, "move", sb_charged, 1, CH_MOVE, NULL);
    wrap(L, "insert", sb_charged, 1, CH_SHIFT, NULL);
    wrap(L, "remove", sb_charged, 1, CH_SHIFT, NULL);
    wrap(L, "concat", sb_charged, 1, CH_CONCAT, NULL);
    lua_pop(L, 1);

    lua_getglobal(L, LUA_UTF8LIBNAME);
    wrap(L, "len", sb_charged, 1, CH_SCAN, NULL);
    wrap(L, "offset", sb_charged, 1, CH_SCAN, NULL);
    lua_pop(L, 1);

    lua_getglobal(L, LUA_COLIBNAME);
    wrap(L, "resume", guard, 0, 0, NULL);
    wrap(L, "close", guard, 0, 0, NULL);
    lua_pop(L, 1);

    /* math.random from the map seed; no reseeding from the clock */
    lua_getglobal(L, LUA_MATHLIBNAME);
    lua_getfield(L, -1, "randomseed");
    lua_pushinteger(L, (lua_Integer)(seed & 0x7fffffffffffffffull));
    lua_pushinteger(L, 0);
    lua_call(L, 2, 0);
    lua_pushnil(L);
    lua_setfield(L, -2, "randomseed");
    lua_pop(L, 1);

    /* the runtime's own objects and tables */
    luaL_newmetatable(L, SHS_MT_TIMER);
    lua_newtable(L);
    sh_script_api_fill(L, SH_API_NS_TIMER);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, timer_tostring); lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    luaL_newmetatable(L, SHS_MT_GAME);
    lua_pushcfunction(L, game_tostring); lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, 0); lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    lua_newtable(L); lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_TIMERS);
    lua_newtable(L); lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_LOADED);
    lua_newtable(L);
    lua_newtable(L);
    lua_pushstring(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_RUNS);
}

#include "script_api_core_base.gen.h"

void shs_api_register_base(void)
{
    sh_script_api_add_rows(k_api_core_base, K_API_CORE_BASE_COUNT);
}
