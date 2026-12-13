/* Shared client-side argument and engine adapters. */
#ifndef SH_SCRIPT_UI_H
#define SH_SCRIPT_UI_H
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_api_common.h"
#include "../../../signatures.h"

#define UI_FAULT (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
#define UI_FIELD(p, offset, type) (*(type *)((uint8_t *)(p) + (offset)))

static inline int ui_bool(lua_State *L, int ok) { lua_pushboolean(L, ok); return 1; }
static inline int ui_nil(lua_State *L) { lua_pushnil(L); return 1; }
static inline int ui_failed(lua_State *L, const char *why)
{
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
}

static inline lua_State *ui_state(lua_State *L)
{
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    lua_State *main = lua_tothread(L, -1);
    lua_pop(L, 1);
    return main;
}

static inline const char *ui_string(lua_State *L, int i)
{
    size_t len;
    luaL_checktype(L, i, LUA_TSTRING);
    const char *s = lua_tolstring(L, i, &len);
    if (strlen(s) != len) sh_script_refuse(L, "Use text without embedded zero bytes");
    return s;
}

/* Validate against the generated options, including calls made through a saved namespace. */
static inline void ui_opts(lua_State *L, int i, int part, const char *name)
{
    const sh_api_row_info *row = NULL;
    if (lua_gettop(L) > i) sh_script_refuse(L, "%s takes its options in a single table", name);
    if (lua_isnoneornil(L, i)) return;
    if (!lua_istable(L, i)) sh_script_refuse(L, "%s needs an options table", name);
    for (unsigned k = 0; k < SH_API_ROW_COUNT; ++k) {
        const sh_api_row_info *r = SH_API_ROWS + k;
        if (r->part == part && r->opts_count && !strcmp(name, r->name)) { row = r; break; }
    }
    lua_pushnil(L);
    while (lua_next(L, i)) {
        const char *key = ui_string(L, -2);
        unsigned j = 0;
        while (row && j < row->opts_count && strcmp(key, SH_API_OPTS[row->opts + j].name)) ++j;
        if (!row || j == row->opts_count)
            sh_script_refuse(L, "%s has no option named %s, use a documented option", name, key);
        lua_pop(L, 1);
    }
}

static inline int ui_field(lua_State *L, int i, const char *key)
{
    if (!lua_istable(L, i)) return 0;
    lua_pushstring(L, key);
    if (lua_rawget(L, i) != LUA_TNIL) return 1;
    lua_pop(L, 1);
    return 0;
}
static inline double ui_num(lua_State *L, int i, const char *key, double fallback)
{
    if (!ui_field(L, i, key)) return fallback;
    double v = sh_script_api_check_number(L, -1, "UI", key);
    lua_pop(L, 1);
    return v;
}
static inline lua_Integer ui_int(lua_State *L, int i, const char *key, lua_Integer fallback)
{
    if (!ui_field(L, i, key)) return fallback;
    lua_Integer v = luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    return v;
}
static inline int ui_flag(lua_State *L, int i, const char *key, int fallback)
{
    if (!ui_field(L, i, key)) return fallback;
    if (!lua_isboolean(L, -1)) sh_script_refuse(L, "%s needs true or false", key);
    int v = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
}
static inline const char *ui_str(lua_State *L, int i, const char *key, const char *fallback)
{
    if (!ui_field(L, i, key)) return fallback;
    const char *v = ui_string(L, -1);
    lua_pop(L, 1);
    return v;
}
static inline int ui_align(lua_State *L, const char *value)
{
    if (!strcmp(value, "left")) return 0;
    if (!strcmp(value, "right")) return 1;
    if (!strcmp(value, "center")) return 2;
    return sh_script_refuse(L, "Use left, center or right for alignment");
}

#ifndef SH_SCRIPT_PURE
static inline void *ui_sig(const uint8_t *base, sh_sig_id id)
{
    sig_result r;
    return base && sh_sig_resolve_id(base, id, &r) == SIG_OK ? (void *)r.addr : NULL;
}
static inline void *ui_relative(const uint8_t *end)
{
    int32_t displacement;
    memcpy(&displacement, end - 4, 4);
    return (void *)(end + displacement);
}
#endif

typedef struct ui_event {
    int type, value, value2, length;
    void *data;
    int device;
} ui_event;

#ifdef SH_SCRIPT_PURE
void sh_ui_input_test(const void *table, const uint8_t *state, const uint8_t *binds, void **slot,
                      int (*open_dialog)(unsigned, unsigned, const char *), int (*answer)(int), void (*close)(int));
#endif
void sh_ui_input_register(const uint8_t *base);
void sh_ui_player_register(const uint8_t *base);
void sh_ui_movie_register(const uint8_t *base);
int sh_ui_input_push(lua_State *L, void *context);
int sh_ui_input_result(lua_State *L, int first, int count, void *context);
int sh_ui_queue_movie(uint64_t id, int time, int flag);
void sh_ui_draw_movie(uint64_t id, void *gui, int time, int flag);
#endif
