#ifndef SH_RENDER_COLOUR_H
#define SH_RENDER_COLOUR_H
#include "../../../sdkwords.h"
#include "../../script_api_common.h"

static inline int read_colour(lua_State *L, int idx, const char *call, const char *what, float out[4], int linear)
{
    int k, n;
    if (!lua_istable(L, idx)) sh_script_refuse(L, "\"%s\" needs %s as { r, g, b }, got %s", call, what, luaL_typename(L, idx));
    n = (int)lua_rawlen(L, idx);
    if (n < 3 || n > 4) sh_script_refuse(L, "\"%s\" needs %s as { r, g, b }", call, what);
    out[3] = 1.0f;
    for (k = 0; k < n; k++) {
        double x;
        lua_rawgeti(L, idx, k + 1);
        if (!lua_isnumber(L, -1)) sh_script_refuse(L, "\"%s\" needs numbers in %s", call, what);
        x = lua_tonumber(L, -1);
        lua_pop(L, 1);
        if (!(x >= 0.0 && x <= 1.0)) sh_script_refuse(L, "\"%s\" needs %s from 0 to 1, got %g", call, what, x);
        out[k] = linear && k < 3 ? (float)sdk_srgb_decode(x) : (float)x;
    }
    return 1;
}

#endif
