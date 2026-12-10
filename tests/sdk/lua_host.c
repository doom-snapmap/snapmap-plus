/* lua_host.c -- a small stand-alone Lua 5.4 host for the SDK library tests (tests\sdk\test_*.lua).
 *
 * tests\run-tests.ps1 builds it from the Lua the product ships (src\third_party\lua: the core and the base,
 * coroutine, math, string, table and utf8 libraries), so the library code is tested on the interpreter it runs on.
 * The product carries no package, io or os library, so this file supplies the little the tests use:
 *
 *   package.path, package.loaded, require     (Lua files only, the ?-template search)
 *   io.open(path[, mode]) -> file with :read("a" | "l" | "n"), :lines(), :write(...), :close()
 *   io.write(...), os.exit([code]), os.getenv(name), os.clock(), os.time()
 *
 * Usage: lua54 script.lua [args...]   |   lua54 -e "chunk"   (tests\sdk\run.ps1 -Lua takes it too)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include "../../src/third_party/lua/lua.h"
#include "../../src/third_party/lua/lauxlib.h"
#include "../../src/third_party/lua/lualib.h"

/* ---- require ---- */
static int l_require(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    const char *path, *p;
    int loaded, tried;
    lua_settop(L, 1);
    lua_getglobal(L, "package");                 /* 2 */
    lua_getfield(L, 2, "loaded");                /* 3 */
    loaded = 3;
    lua_getfield(L, loaded, name);
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
    lua_getfield(L, 2, "path");                  /* 4 */
    path = lua_tostring(L, 4);
    if (!path) return luaL_error(L, "package.path is not text");
    lua_pushstring(L, "");                       /* 5: the files tried */
    tried = 5;
    for (p = path; *p; ) {
        const char *end = strchr(p, ';');
        size_t n = end ? (size_t)(end - p) : strlen(p), i;
        char file[1024];
        size_t o = 0;
        FILE *f;
        for (i = 0; i < n && o + strlen(name) + 2 < sizeof file; i++) {
            if (p[i] == '?') {
                const char *c;
                for (c = name; *c; c++) file[o++] = *c == '.' ? '/' : *c;
            } else file[o++] = p[i];
        }
        file[o] = 0;
        p += n + (end ? 1 : 0);
        if (!o) continue;
        f = fopen(file, "rb");
        if (!f) {
            lua_pushvalue(L, tried);
            lua_pushfstring(L, "\n\tno file '%s'", file);
            lua_concat(L, 2);
            lua_replace(L, tried);
            continue;
        }
        fclose(f);
        if (luaL_loadfilex(L, file, "t") != LUA_OK) return lua_error(L);
        lua_pushstring(L, name);
        lua_pushstring(L, file);
        lua_call(L, 2, 1);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushboolean(L, 1); }
        lua_pushvalue(L, -1);
        lua_setfield(L, loaded, name);
        return 1;
    }
    return luaL_error(L, "module '%s' not found:%s", name, lua_tostring(L, tried));
}

/* ---- io ---- */
#define FILE_MT "luahost.file"
typedef struct { FILE *f; } file_ud;

static FILE *tofile(lua_State *L)
{
    file_ud *u = (file_ud *)luaL_checkudata(L, 1, FILE_MT);
    if (!u->f) luaL_error(L, "attempt to use a closed file");
    return u->f;
}

static int read_line(lua_State *L, FILE *f)
{
    luaL_Buffer b;
    int c, any = 0;
    luaL_buffinit(L, &b);
    while ((c = fgetc(f)) != EOF) {
        any = 1;
        if (c == '\n') break;
        luaL_addchar(&b, (char)c);
    }
    luaL_pushresult(&b);
    if (!any) { lua_pop(L, 1); lua_pushnil(L); return 1; }
    {   /* drop a trailing \r */
        size_t n;
        const char *s = lua_tolstring(L, -1, &n);
        if (n && s[n - 1] == '\r') { lua_pushlstring(L, s, n - 1); lua_remove(L, -2); }
    }
    return 1;
}

static int f_read(lua_State *L)
{
    FILE *f = tofile(L);
    const char *fmt = luaL_optstring(L, 2, "l");
    if (*fmt == '*') fmt++;
    if (*fmt == 'a') {
        luaL_Buffer b;
        char chunk[4096];
        size_t n;
        luaL_buffinit(L, &b);
        while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) luaL_addlstring(&b, chunk, n);
        luaL_pushresult(&b);
        return 1;
    }
    if (*fmt == 'n') {
        double d;
        if (fscanf(f, "%lf", &d) == 1) lua_pushnumber(L, d);
        else lua_pushnil(L);
        return 1;
    }
    return read_line(L, f);
}

static int lines_next(lua_State *L)
{
    file_ud *u = (file_ud *)lua_touserdata(L, lua_upvalueindex(1));
    if (!u->f) { lua_pushnil(L); return 1; }
    return read_line(L, u->f);
}

static int f_lines(lua_State *L)
{
    tofile(L);
    lua_pushvalue(L, 1);
    lua_pushcclosure(L, lines_next, 1);
    return 1;
}

static int write_values(lua_State *L, FILE *f, int first)
{
    int i, n = lua_gettop(L);
    for (i = first; i <= n; i++) {
        size_t len;
        const char *s = luaL_tolstring(L, i, &len);
        fwrite(s, 1, len, f);
        lua_pop(L, 1);
    }
    return 0;
}

static int f_write(lua_State *L) { write_values(L, tofile(L), 2); lua_pushvalue(L, 1); return 1; }

static int f_close(lua_State *L)
{
    file_ud *u = (file_ud *)luaL_checkudata(L, 1, FILE_MT);
    if (u->f) { fclose(u->f); u->f = NULL; }
    lua_pushboolean(L, 1);
    return 1;
}

static int io_open(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1), *mode = luaL_optstring(L, 2, "r");
    FILE *f = fopen(path, mode);
    file_ud *u;
    if (!f) {
        lua_pushnil(L);
        lua_pushfstring(L, "%s: %s", path, strerror(errno));
        return 2;
    }
    u = (file_ud *)lua_newuserdatauv(L, sizeof *u, 0);
    u->f = f;
    luaL_setmetatable(L, FILE_MT);
    return 1;
}

static int io_write(lua_State *L) { write_values(L, stdout, 1); return 0; }

/* ---- os ---- */
static int os_exit(lua_State *L)
{
    int code = lua_isboolean(L, 1) ? (lua_toboolean(L, 1) ? 0 : 1) : (int)luaL_optinteger(L, 1, 0);
    fflush(stdout);
    exit(code);
    return 0;
}
static int os_getenv(lua_State *L) { lua_pushstring(L, getenv(luaL_checkstring(L, 1))); return 1; }
static int os_clock(lua_State *L) { lua_pushnumber(L, (lua_Number)clock() / CLOCKS_PER_SEC); return 1; }
static int os_time(lua_State *L) { lua_pushinteger(L, (lua_Integer)time(NULL)); return 1; }

static void open_libs(lua_State *L)
{
    static const luaL_Reg libs[] = {
        { LUA_GNAME, luaopen_base }, { LUA_COLIBNAME, luaopen_coroutine }, { LUA_TABLIBNAME, luaopen_table },
        { LUA_STRLIBNAME, luaopen_string }, { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 },
        { NULL, NULL }
    };
    static const luaL_Reg file_methods[] = {
        { "read", f_read }, { "lines", f_lines }, { "write", f_write }, { "close", f_close }, { NULL, NULL }
    };
    static const luaL_Reg io_lib[] = { { "open", io_open }, { "write", io_write }, { NULL, NULL } };
    static const luaL_Reg os_lib[] = {
        { "exit", os_exit }, { "getenv", os_getenv }, { "clock", os_clock }, { "time", os_time }, { NULL, NULL }
    };
    const luaL_Reg *l;
    for (l = libs; l->func; l++) { luaL_requiref(L, l->name, l->func, 1); lua_pop(L, 1); }
    luaL_newmetatable(L, FILE_MT);
    luaL_newlib(L, file_methods);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, f_close);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
    luaL_newlib(L, io_lib);
    lua_setglobal(L, "io");
    luaL_newlib(L, os_lib);
    lua_setglobal(L, "os");
    lua_newtable(L);
    lua_pushstring(L, "./?.lua");
    lua_setfield(L, -2, "path");
    lua_newtable(L);
    lua_setfield(L, -2, "loaded");
    lua_setglobal(L, "package");
    lua_pushcfunction(L, l_require);
    lua_setglobal(L, "require");
}

static int traceback(lua_State *L)
{
    const char *msg = lua_tostring(L, 1);
    luaL_traceback(L, L, msg ? msg : "(error object is not text)", 1);
    return 1;
}

int main(int argc, char **argv)
{
    lua_State *L = luaL_newstate();
    int status, i, script = 1;
    if (!L) { fprintf(stderr, "luahost: not enough memory\n"); return 1; }
    open_libs(L);
    if (argc < 2) { fprintf(stderr, "usage: lua54 script.lua [args] | lua54 -e chunk\n"); return 1; }
    lua_pushcfunction(L, traceback);
    if (!strcmp(argv[1], "-e") && argc >= 3) {
        status = luaL_loadbufferx(L, argv[2], strlen(argv[2]), "=(command line)", "t");
        script = 2;
    } else {
        status = luaL_loadfilex(L, argv[1], "t");
    }
    lua_newtable(L);
    for (i = 0; i < argc; i++) { lua_pushstring(L, argv[i]); lua_rawseti(L, -2, i - script); }
    lua_setglobal(L, "arg");
    if (status == LUA_OK) status = lua_pcall(L, 0, 0, 1);
    if (status != LUA_OK) {
        fprintf(stderr, "lua54: %s\n", lua_tostring(L, -1));
        lua_close(L);
        return 1;
    }
    lua_close(L);
    return 0;
}
