#include <stdlib.h>
#include <string.h>
#include "render_options.h"
#include "../../script_internal.h"
#include "../entity/script_api_tint.h"

static int nil1(lua_State *L) { lua_pushnil(L); return 1; }

/* e:recolour{ primary = {r,g,b}, secondary = ..., pattern = { {r,g,b}, {r,g,b} }, scratches = ..., dirt = ...,
 * glow = ..., seconds = s }: the colour regions of DOOM 2016's customization template (skinvmtr_custom and its
 * family), which the engine writes per render entity (VK FUN_140fdeb70 / FUN_140fdf770) through the parm set
 * lerpRenderParmFrom uses. Colours are sRGB decoded; a region keeps its last colour per entity so a fade starts
 * from it. Answers true when every parm was sent; an entity without colour regions is unchanged. */
#include "render_colour.h"

typedef struct recolour_rec { sh_script_handle h; int parm; float v[4]; } recolour_rec;
static recolour_rec g_recolour[512];
static int g_recolour_next;

static recolour_rec *recolour_find(sh_script_handle h, int parm, int make)
{
    int i;
    for (i = 0; i < (int)(sizeof g_recolour / sizeof g_recolour[0]); i++)
        if (g_recolour[i].h == h && g_recolour[i].parm == parm) return &g_recolour[i];
    if (!make) return NULL;
    i = g_recolour_next;
    g_recolour_next = (g_recolour_next + 1) % (int)(sizeof g_recolour / sizeof g_recolour[0]);
    g_recolour[i].h = h;
    g_recolour[i].parm = parm;
    return &g_recolour[i];
}

static int l_recolour(lua_State *L)
{
    static const struct { sdk_word_id word; const char *parm[2]; } REGIONS[] = {
        { SDK_R_PRIMARY, { "customprimaryalbedo", NULL } },     { SDK_R_SECONDARY, { "customsecondaryalbedo", NULL } },
        { SDK_R_PATTERN, { "custompatternalbedo0", "custompatternalbedo1" } },
        { SDK_R_SCRATCHES, { "customscratchalbedo", NULL } },   { SDK_R_DIRT, { "customdirtalbedo", NULL } },
        { SDK_R_GLOW, { "custombloomalbedo", NULL } },
    };
    const char *call = SDK_W(C_RECOLOUR);
    const sh_script_engine *e = sh_script_api_engine();
    sh_script_handle h;
    void *ent = sh_script_api_entity(L, 1, call, &h);
    double seconds = 0;
    int ms, ok = 1, r, i;
    if (!lua_istable(L, 2))
        sh_script_refuse(L, "\"%s\" takes a table of colours, as in e:%s{ %s = { 1, 0, 0 } }", call, call, SDK_W(R_PRIMARY));
    /* every key is a region or the seconds */
    lua_pushnil(L);
    while (lua_next(L, 2)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        int known = k && !strcmp(k, SDK_W(R_SECONDS));
        for (r = 0; k && r < (int)(sizeof REGIONS / sizeof REGIONS[0]); r++) if (!strcmp(k, sdk_word(REGIONS[r].word))) known = 1;
        if (!known)
            sh_script_refuse(L, "\"%s\" knows no region \"%s\"; write %s, %s, %s, %s, %s or %s, and %s", call,
                             k ? k : "(a number)", SDK_W(R_PRIMARY), SDK_W(R_SECONDARY), SDK_W(R_PATTERN),
                             SDK_W(R_SCRATCHES), SDK_W(R_DIRT), SDK_W(R_GLOW), SDK_W(R_SECONDS));
        lua_pop(L, 1);
    }
    lua_getfield(L, 2, SDK_W(R_SECONDS));
    if (!lua_isnil(L, -1)) {
        if (!lua_isnumber(L, -1)) sh_script_refuse(L, "\"%s\" needs the seconds as a number", call);
        seconds = lua_tonumber(L, -1);
        if (!(seconds >= 0.0 && seconds <= SH_TINT_MAX_SECONDS))
            sh_script_refuse(L, "\"%s\" needs the seconds to fade over from 0 to %g, got %g", call, SH_TINT_MAX_SECONDS, seconds);
    }
    lua_pop(L, 1);
    if (!ent || !e || !e->decl) return nil1(L);
    ms = sh_tint_duration_ms(seconds);
    for (r = 0; r < (int)(sizeof REGIONS / sizeof REGIONS[0]); r++) {
        float c[2][4];
        int n = REGIONS[r].parm[1] ? 2 : 1;
        if (lua_getfield(L, 2, sdk_word(REGIONS[r].word)) == LUA_TNIL) { lua_pop(L, 1); continue; }
        if (n == 2) {
            if (!lua_istable(L, -1) || lua_rawlen(L, -1) != 2)
                sh_script_refuse(L, "\"%s\" needs %s as two colours, { { r, g, b }, { r, g, b } }", call, sdk_word(REGIONS[r].word));
            for (i = 0; i < 2; i++) {
                lua_rawgeti(L, -1, i + 1);
                read_colour(L, lua_gettop(L), call, sdk_word(REGIONS[r].word), c[i], 1);
                lua_pop(L, 1);
            }
        } else read_colour(L, lua_gettop(L), call, sdk_word(REGIONS[r].word), c[0], 1);
        lua_pop(L, 1);
        for (i = 0; i < n; i++) {
            void *decl = e->decl("renderParm", REGIONS[r].parm[i]);
            recolour_rec *rec = recolour_find(h, r * 2 + i, 1);
            sh_script_earg ev[6];
            float from[4];
            if (!decl) { ok = 0; continue; }
            memcpy(from, rec->h == h && (rec->v[0] || rec->v[1] || rec->v[2] || rec->v[3]) ? rec->v : c[i], sizeof from);
            memset(ev, 0, sizeof ev);
            ev[0].type = 'd'; ev[0].p = decl;
            ev[1] = sh_script_earg_vec(from);
            ev[2] = sh_script_earg_float(from[3]);
            ev[3] = sh_script_earg_vec(c[i]);
            ev[4] = sh_script_earg_float(c[i][3]);
            ev[5] = sh_script_earg_int(ms);
            if (!sh_script_api_event(ent, "lerpRenderParmFrom", ev, 6, NULL)) ok = 0;
            memcpy(rec->v, c[i], sizeof rec->v);
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

/* set_environment(name): the mod's environment (an env decl written `type environment`, modenv.h) laid over the
 * level's own on the players' views, blending in over its `blend`, by the fx it compiles to (FX_ENV_CHANGE items,
 * VK FUN_1416f0240 case 0xb) played by its emitter. clear_environment() releases the values with the same blend; a
 * mod has one environment at a time, and near the entity limit it is skipped with a log line. */
#define SHS_REG_ENV "sh.sdk.environment"

static void env_stop(lua_State *L)
{
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_ENV) != LUA_TNIL) {
        void *ent = sh_script_api_entity(L, lua_gettop(L), SDK_W(C_CLEAR_ENVIRONMENT), NULL);
        if (ent) sh_script_api_post(ent, "remove", NULL, 0);
    }
    lua_pop(L, 1);
    lua_pushnil(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_ENV);
    lua_pushnil(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_ENV ".name");
}

#define ENV_AREA_MT "snapmap-plus.environment-area"
#define ENV_AREAS "sh.sdk.environmentAreas"

static int env_area_close(lua_State *L)
{
    sh_script_env_area *area = (sh_script_env_area *)luaL_checkudata(L, 1, ENV_AREA_MT);
    const sh_script_sdk_runtime *rt = sh_script_sdk_runtime_get();
    int ok = !area->decl || (rt->remove_area && rt->remove_area(area));
    if (ok) area->decl = NULL;
    lua_pushboolean(L, ok);
    return 1;
}

static int env_area_remove(lua_State *L)
{
    env_area_close(L);
    if (lua_toboolean(L, -1)) {
        luaL_getsubtable(L, LUA_REGISTRYINDEX, ENV_AREAS);
        lua_pushvalue(L, 1);
        lua_pushnil(L);
        lua_rawset(L, -3);
        lua_pop(L, 1);
    }
    return 1;
}

static int l_environment_area(lua_State *L)
{
    const char *call = SDK_W(C_ENVIRONMENT_AREA);
    const char *name = sh_script_check_name(L, 1, call, 0, NULL);
    const sh_script_sdk_runtime *rt = sh_script_sdk_runtime_get();
    float a[3], b[3], bounds[6], volume = 1;
    sh_script_api_check_vec(L, 2, call, "first corner", a);
    sh_script_api_check_vec(L, 3, call, "opposite corner", b);
    for (unsigned i = 0; i < 3; i++) {
        bounds[i] = fminf(a[i], b[i]);
        bounds[i + 3] = fmaxf(a[i], b[i]);
        volume *= bounds[i + 3] - bounds[i];
    }
    if (!(volume > 0) || !isfinite(volume))
        sh_script_refuse(L, "\"%s\" needs two corners enclosing a box with width, length and height", call);
    if (!rt->add_area || !rt->remove_area) return nil1(L);
    if (luaL_newmetatable(L, ENV_AREA_MT)) {
        lua_pushcfunction(L, env_area_close);
        lua_setfield(L, -2, "__gc");
        lua_newtable(L);
        sh_script_api_fill(L, SH_API_NS_ENV_AREA);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
    sh_script_env_area *area = (sh_script_env_area *)lua_newuserdatauv(L, sizeof *area, 0);
    memset(area, 0, sizeof *area);
    memcpy(area->bounds, bounds, sizeof bounds);
    int status = rt->add_area(name, area);
    if (status < 0) sh_script_refuse(L, "\"%s\" needs an environment from this mod's environments folder", call);
    if (!status) return nil1(L);
    luaL_setmetatable(L, ENV_AREA_MT);
    luaL_getsubtable(L, LUA_REGISTRYINDEX, ENV_AREAS);
    lua_pushvalue(L, -2);
    lua_pushboolean(L, 1);
    lua_rawset(L, -3);
    lua_pop(L, 1);
    return 1;
}

static int l_set_environment(lua_State *L)
{
    const char *call = SDK_W(C_SET_ENVIRONMENT);
    const char *name = sh_script_check_name(L, 1, call, 0, NULL);
    const sh_script_sdk_runtime *rt = sh_script_sdk_runtime_get();
    float origin[3] = { 0, 0, 0 };
    int opts = render_opts(L, 2);
    float yaw = render_float(L, opts, "yaw", 0);
    if (opts) {
        if (lua_getfield(L, opts, "origin") != LUA_TNIL)
            sh_script_api_check_vec(L, -1, call, "emitter position", origin);
        lua_pop(L, 1);
    }
    char *em = rt->environment_emitter ? rt->environment_emitter(name) : NULL;
    if (!em) {
        if (!rt->environment_emitter) return nil1(L);
        sh_script_refuse(L, "\"%s\" knows no environment \"%s\" of this mod; write one as environments/%s.decl "
                            "whose first key is 'type environment'", call, lua_tostring(L, 1), lua_tostring(L, 1));
    }
    env_stop(L);
    if (!sh_script_api_has_room()) {
        free(em);
        if (rt->log) rt->log("Mod scripts: an environment was not set because the game holds nearly all the entities it can");
        return nil1(L);
    }
    lua_pushstring(L, em);
    free(em);
    sh_script_api_spawn_def(L, lua_tostring(L, -1), origin, yaw);
    lua_remove(L, -2);
    if (lua_isnil(L, -1)) return 1;
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_ENV);
    lua_pushvalue(L, 1);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_ENV ".name");
    lua_pop(L, 1);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_clear_environment(lua_State *L)
{
    env_stop(L);
    lua_pushboolean(L, 1);
    return 1;
}

#include "script_api_render_environment.gen.h"

void sh_render_environment_register(void)
{
    sh_script_api_add_rows(k_api_render_environment, K_API_RENDER_ENVIRONMENT_COUNT);
}
