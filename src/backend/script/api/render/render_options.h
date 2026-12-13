#ifndef SH_RENDER_OPTIONS_H
#define SH_RENDER_OPTIONS_H

#include <math.h>
#include "../../script_api_common.h"

static inline int render_opts(lua_State *L, int i)
{
    if (lua_isnoneornil(L, i)) return 0;
    luaL_checktype(L, i, LUA_TTABLE);
    return lua_absindex(L, i);
}

static inline float render_number(lua_State *L, int i)
{
    float f = (float)luaL_checknumber(L, i);
    if (!isfinite(f)) luaL_error(L, "render values must be finite");
    return f;
}

static inline float render_at(lua_State *L, int t, int i)
{
    lua_rawgeti(L, t, i);
    float f = render_number(L, -1);
    lua_pop(L, 1);
    return f;
}

static inline float render_float(lua_State *L, int t, const char *key, float fallback)
{
    if (!t) return fallback;
    if (lua_getfield(L, t, key) != LUA_TNIL) fallback = render_number(L, -1);
    lua_pop(L, 1);
    return fallback;
}

static inline int render_flag(lua_State *L, int t, const char *key, int fallback)
{
    if (!t) return fallback;
    if (lua_getfield(L, t, key) != LUA_TNIL) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        fallback = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);
    return fallback;
}

static inline void render_color(lua_State *L, int i, float rgba[4])
{
    luaL_checktype(L, i, LUA_TTABLE);
    i = lua_absindex(L, i);
    for (int k = 0; k < 4; ++k) {
        rgba[k] = k == 3 && lua_rawlen(L, i) == 3 ? 1 : render_at(L, i, k + 1);
        if (rgba[k] < 0 || rgba[k] > 1)
            sh_script_refuse(L, "render needs four colour channels between zero and one");
    }
}

static inline void render_opt_color(lua_State *L, int t, float rgba[4])
{
    if (!t) return;
    if (lua_getfield(L, t, "color") != LUA_TNIL) render_color(L, -1, rgba);
    lua_pop(L, 1);
}
#endif
