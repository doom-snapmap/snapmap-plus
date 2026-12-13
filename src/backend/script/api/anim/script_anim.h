/* Shared MD6 access for the model and channel parts. */
#pragma once
#include <windows.h>
#include <stdint.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_api_common.h"

typedef struct sh_anim_model {
    sh_script_handle handle;
    void *entity, *tree, *decl, *model, *skel;
} sh_anim_model;

typedef struct sh_anim_host {
    void *(*game)(void);
    const void *(*clip)(const char *);
} sh_anim_host;

void sh_anim_register(const sh_anim_host *host);
void sh_anim_channel_register(const sh_anim_host *host);
void sh_anim_channel_gone(sh_script_handle handle);
int sh_anim_model_of(lua_State *L, const char *call, sh_anim_model *m);
int sh_anim_current(const sh_anim_model *m);
static inline void sh_anim_options(lua_State *L, int index, const char *call, const char *const *keys)
{
    if (lua_isnoneornil(L, index)) {
        lua_settop(L, index - 1);
        lua_newtable(L);
        return;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    lua_pushnil(L);
    while (lua_next(L, index)) {
        size_t len;
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tolstring(L, -2, &len) : NULL;
        if (!key || strlen(key) != len) luaL_error(L, "%s needs option names as text", call);
        int i = 0;
        while (keys[i] && strcmp(key, keys[i])) i++;
        if (!keys[i]) luaL_error(L, "%s has no option named %s", call, key);
        lua_pop(L, 1);
    }
}

static inline double sh_anim_number(lua_State *L, int index, const char *call, const char *key, double fallback, double max)
{
    lua_pushstring(L, key);
    lua_rawget(L, index);
    double value = lua_isnil(L, -1) ? fallback : sh_script_api_check_number(L, -1, call, key);
    lua_pop(L, 1);
    if (!(value >= 0 && value <= max))
        luaL_error(L, "%s needs %s between zero and %f", call, key, max);
    return value;
}

/* Verified build 13954591 offsets, in bytes on both renderers. Only used
 * inside the engine access fence. No Lua allocation or error under the fence. */
#define ANIM_AT(type, p, offset) (*(type *)((uint8_t *)(p) + (offset)))
#define ANIM_PTR(p, offset) ANIM_AT(void *, p, offset)
#define ANIM_FN(name, type) ((type)sh_sig_address(SH_SIG_##name))
#define ANIM_AV (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
static inline void *sh_anim_slot(void *p, int offset)
{
    return ANIM_PTR(ANIM_PTR(p, 0), offset);
}
static inline int sh_anim_fail(lua_State *L, int action, const char *why)
{
    if (action) lua_pushboolean(L, 0);
    else lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
}
static inline int sh_anim_ok(lua_State *L)
{
    lua_pushboolean(L, 1);
    return 1;
}
