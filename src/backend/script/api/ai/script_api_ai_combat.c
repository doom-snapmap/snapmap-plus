/* Pain and twitch response bindings. The legacy pure harness embeds this part in its host. */
#if !defined(SH_SCRIPT_PURE) || defined(SH_AI_EMBED_COMBAT)
#include <string.h>
#include <stdlib.h>
#include "../../script_api_common.h"
#include "script_api_ai_combat.h"
static const sh_script_combat_engine *combat_ops;
static sh_ai_store_twitch store_twitch;
static int ai_bool(lua_State *L, int b) { lua_pushboolean(L, b); return 1; }
static int ai_nil(lua_State *L) { lua_pushnil(L); return 1; }

/* Install an owned demon's damage bands and named overrides once at spawn. */
static int l_twitch_response(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai = sh_script_api_entity(L, 1, "twitch_response", &h);
    size_t n, i, names = 0, bytes;
    float last = -1, *weight;
    twitch_row *rows;
    twitch_profile *p = NULL;
    char *name;
    if (ai && sh_script_api_kind(ai) != SH_SCRIPT_KIND_AI)
        return sh_script_refuse(L, "twitch_response needs a demon");
    luaL_checktype(L, 2, LUA_TTABLE);
    n = lua_rawlen(L, 2);
    if (n > (SIZE_MAX - sizeof *p) / sizeof *rows) return luaL_error(L, "twitch response is too large");
    rows = (twitch_row *)lua_newuserdatauv(L, n * sizeof *rows, 0);
    for (i = 0; i < n; i++) {
        size_t len;
        lua_rawgeti(L, 2, (lua_Integer)i + 1);
        luaL_checktype(L, -1, LUA_TTABLE);
        lua_rawgeti(L, -1, 1);
        rows[i].decl = NULL;
        if (lua_type(L, -1) == LUA_TSTRING) {
            rows[i].decl = lua_tolstring(L, -1, &len);
            if (!len || strlen(rows[i].decl) != len || names > SIZE_MAX - len - 1)
                return sh_script_refuse(L, "twitch_response needs a damage name");
            names += len + 1;
        } else {
            rows[i].limit = (float)sh_script_api_check_number(L, -1, "twitch_response", "the upper damage limit");
            if (rows[i].limit < 0 || rows[i].limit <= last)
                return sh_script_refuse(L, "twitch_response damage limits must increase from zero or above");
            last = rows[i].limit;
        }
        lua_pop(L, 1);
        lua_rawgeti(L, -1, 2);
        rows[i].scale = (float)sh_script_api_check_number(L, -1, "twitch_response", "the animation weight multiplier");
        if (rows[i].scale < 0) return sh_script_refuse(L, "twitch_response needs a nonnegative weight multiplier");
        lua_pop(L, 2);
    }
    if (!ai || !combat_ops->twitch_weight || !(weight = combat_ops->twitch_weight(ai))) return ai_bool(L, 0);
    if (n) {
        bytes = sizeof *p + n * sizeof *rows;
        if (names > SIZE_MAX - bytes || !(p = (twitch_profile *)malloc(bytes + names))) return luaL_error(L, "out of memory");
        p->owner = ai;
        p->weight = weight;
        p->count = n;
        memcpy(p->rows, rows, n * sizeof *rows);
        name = (char *)(p->rows + n);
        for (i = 0; i < n; i++) if (rows[i].decl) {
            size_t len = strlen(rows[i].decl) + 1;
            p->rows[i].decl = name;
            memcpy(name, rows[i].decl, len);
            name += len;
        }
    }
    if (!store_twitch(h, p, weight) && n) { free(p); return luaL_error(L, "out of memory"); }
    return ai_bool(L, 1);
}

/* e:pain() -> the pain reaction playing, or nil */
static int l_pain(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "pain", NULL);
    int r;
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_AI || !combat_ops->pain_reaction) return ai_nil(L);
    r = combat_ops->pain_reaction(ent);
    if (r <= SH_COMBAT_PAIN_NONE || !sh_script_combat_pain_name(r)) return ai_nil(L);
    lua_pushstring(L, sh_script_combat_pain_name(r));
    return 1;
}

#include "script_api_ai_combat.gen.h"

void sh_ai_combat_register(const sh_script_combat_engine *engine, sh_ai_store_twitch store)
{
    combat_ops = engine;
    store_twitch = store;
    sh_script_api_add_rows(k_api_ai_combat, K_API_AI_COMBAT_COUNT);
}
#endif
