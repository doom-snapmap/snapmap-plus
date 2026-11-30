/* script_api_player.c -- Player Input, Player Physics, native 3D WaterMove
 * swimming, impulses, gravity, and movement-mode API for the DOOM 2016 Engine
 * API. Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_player.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../hook.h"
#include "script_api_reflect.h"
#endif

static const sh_script_player_engine *g_pe;
static int g_player_registered;

void sh_script_player_set_engine(const sh_script_player_engine *engine)
{
    g_pe = engine;
    sh_script_api_set_player_velocity(engine ? engine->get_velocity : NULL,
                                      engine ? engine->set_velocity : NULL);
}

static const struct { const char *name; uint32_t bit; } k_buttons[] = {
    { "ATTACK1",       0x00000001u }, { "PRIMARY",       0x00000001u },
    { "ATTACK2",       0x00000002u }, { "MELEE",         0x00000002u },
    { "ALTFIRE",       0x00000004u }, { "SECONDARY",     0x00000004u },
    { "USE",           0x00000008u },
    { "ZOOM",          0x00000010u },
    { "SPRINT",        0x00000020u }, { "OBJECTIVES",    0x00000020u },
    { "CHANGEWEAPON",  0x00000040u },
    { "RELOAD",        0x00000080u }, { "WEAP_RELOAD",   0x00000080u },
    { "WEAP_NEXT",     0x00000100u },
    { "WEAP_PREV",     0x00000200u },
    { "WEAP_0",        0x00000400u }, { "WEAP_1",        0x00000800u },
    { "WEAP_2",        0x00001000u }, { "WEAP_3",        0x00002000u },
    { "WEAP_4",        0x00004000u }, { "WEAP_5",        0x00008000u },
    { "WEAP_6",        0x00010000u }, { "WEAP_7",        0x00020000u },
    { "WEAP_8",        0x00040000u }, { "WEAP_9",        0x00080000u },
    { "SUPERMETER",    0x00100000u },
    { "WALK",          0x00200000u },
    { "QUICK_USE",     0x00400000u }, { "EQUIPMENT",     0x00400000u },
    { "TAUNT_0",       0x00800000u }, { "TAUNT_1",       0x01000000u },
    { "TAUNT_2",       0x02000000u },
};

uint32_t sh_script_player_button_bit(const char *name)
{
    size_t i;
    if (!name || !name[0]) return 0;
    if (!_strnicmp(name, "BUTTON_", 7)) name += 7;
    for (i = 0; i < sizeof k_buttons / sizeof k_buttons[0]; i++)
        if (!_stricmp(name, k_buttons[i].name)) return k_buttons[i].bit;
    return 0;
}

static const char *const k_move_types[] = {
    "normal", "dead", "spectator", "freeze", "noclip", "vehicle_noclip",
    "explicit", "antigravity", "frozen", "hover", "ground_rush", "photomode"
};
#define MOVE_TYPE_COUNT ((int)(sizeof k_move_types / sizeof k_move_types[0]))

int sh_script_player_move_type_id(const char *name)
{
    int i;
    if (!name || !name[0]) return -1;
    if (!_strnicmp(name, "PM_", 3)) name += 3;
    for (i = 0; i < MOVE_TYPE_COUNT; i++)
        if (!_stricmp(name, k_move_types[i])) return i;
    return -1;
}

const char *sh_script_player_move_type_name(int id)
{
    return (id >= 0 && id < MOVE_TYPE_COUNT) ? k_move_types[id] : "unknown";
}

/* ---- Lua methods on player entities ---- */

static void *check_player(lua_State *L, int arg, const char *call)
{
    void *ent = sh_script_api_entity(L, arg, call, NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER) return NULL;
    return ent;
}

static int l_add_impulse(lua_State *L)
{
    void *ply = check_player(L, 1, "add_impulse");
    float v[3];
    sh_script_api_check_vec(L, 2, "add_impulse", "impulse", v);
    lua_pushboolean(L, (ply && g_pe && g_pe->add_impulse) ? g_pe->add_impulse(ply, v) : 0);
    return 1;
}

static int l_set_gravity(lua_State *L)
{
    void *ply = check_player(L, 1, "set_gravity");
    if (lua_type(L, 2) == LUA_TNUMBER) {
        double s = sh_script_api_check_number(L, 2, "set_gravity", "gravity scale");
        lua_pushboolean(L, (ply && g_pe && g_pe->set_gravity_scale) ? g_pe->set_gravity_scale(ply, (float)s) : 0);
        return 1;
    }
    {
        float v[3];
        sh_script_api_check_vec(L, 2, "set_gravity", "gravity", v);
        lua_pushboolean(L, (ply && g_pe && g_pe->set_gravity_vec) ? g_pe->set_gravity_vec(ply, v) : 0);
        return 1;
    }
}

static int l_gravity(lua_State *L)
{
    void *ply;
    float v[3] = { 0, 0, -1066.0f }, scale = 1.0f;
    if (!lua_isnoneornil(L, 2)) return l_set_gravity(L);
    ply = check_player(L, 1, "gravity");
    if (!ply || !g_pe || !g_pe->get_gravity || !g_pe->get_gravity(ply, v, &scale)) {
        lua_pushnil(L);
        return 1;
    }
    sh_script_api_push_vec(L, v);
    lua_pushnumber(L, (lua_Number)scale);
    return 2;
}

static int l_water_level(lua_State *L)
{
    void *ply = check_player(L, 1, "water_level");
    float lvl = 0.0f;
    if (!ply || !g_pe || !g_pe->get_water_level || !g_pe->get_water_level(ply, &lvl)) {
        lua_pushnumber(L, 0.0);
        return 1;
    }
    lua_pushnumber(L, (lua_Number)lvl);
    return 1;
}

static int l_set_water_level(lua_State *L)
{
    void *ply = check_player(L, 1, "set_water_level");
    double lvl = sh_script_api_check_number(L, 2, "set_water_level", "water level");
    if (lvl < 0.0) lvl = 0.0;
    if (lvl > 1.0) lvl = 1.0;
    lua_pushboolean(L, (ply && g_pe && g_pe->set_water_level) ? g_pe->set_water_level(ply, (float)lvl) : 0);
    return 1;
}

static int l_move_type(lua_State *L)
{
    void *ply = check_player(L, 1, "move_type");
    int mode = -1;
    if (!ply || !g_pe || !g_pe->get_move_type || !g_pe->get_move_type(ply, &mode)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, sh_script_player_move_type_name(mode));
    return 1;
}

static int l_set_move_type(lua_State *L)
{
    void *ply = check_player(L, 1, "set_move_type");
    const char *name = sh_script_api_check_text(L, 2, "set_move_type", "a movement mode", SH_SCRIPT_TEXT_ANY);
    int mode = sh_script_player_move_type_id(name);
    if (mode < 0)
        sh_script_refuse(L, "\"set_move_type\" does not know movement mode \"%s\"", name);
    lua_pushboolean(L, (ply && g_pe && g_pe->set_move_type) ? g_pe->set_move_type(ply, mode) : 0);
    return 1;
}

static int l_is_crouching(lua_State *L)
{
    void *ply = check_player(L, 1, "is_crouching");
    int c = 0;
    if (ply && g_pe && g_pe->is_crouching) g_pe->is_crouching(ply, &c);
    lua_pushboolean(L, c != 0);
    return 1;
}

static int l_is_on_ground(lua_State *L)
{
    void *ply = check_player(L, 1, "is_on_ground");
    int g = 0;
    if (ply && g_pe && g_pe->is_on_ground) g_pe->is_on_ground(ply, &g);
    lua_pushboolean(L, g != 0);
    return 1;
}

static int l_view_angles(lua_State *L)
{
    void *ply = check_player(L, 1, "view_angles");
    float a[3] = { 0, 0, 0 };
    if (!ply || !g_pe || !g_pe->get_view_angles || !g_pe->get_view_angles(ply, a)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushnumber(L, a[0]); lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, a[1]); lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, a[2]); lua_setfield(L, -2, "roll");
    return 1;
}

static int l_set_view_angles(lua_State *L)
{
    void *ply = check_player(L, 1, "set_view_angles");
    float a[3] = { 0, 0, 0 };
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_getfield(L, 2, "pitch"); a[0] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, 2, "yaw");   a[1] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, 2, "roll");  a[2] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    } else {
        a[0] = (float)sh_script_api_check_number(L, 2, "set_view_angles", "pitch");
        a[1] = (float)sh_script_api_check_number(L, 3, "set_view_angles", "yaw");
        a[2] = lua_isnoneornil(L, 4) ? 0.0f : (float)sh_script_api_check_number(L, 4, "set_view_angles", "roll");
    }
    lua_pushboolean(L, (ply && g_pe && g_pe->set_view_angles) ? g_pe->set_view_angles(ply, a) : 0);
    return 1;
}

/* ---- cmd helper methods for on.player_input(ply, cmd) ---- */

static uint32_t check_btn_arg(lua_State *L, int idx, const char *call)
{
    if (lua_type(L, idx) == LUA_TNUMBER) return (uint32_t)lua_tointeger(L, idx);
    if (lua_type(L, idx) == LUA_TSTRING) {
        uint32_t bit = sh_script_player_button_bit(lua_tostring(L, idx));
        if (!bit) sh_script_refuse(L, "\"%s\" does not know button \"%s\"", call, lua_tostring(L, idx));
        return bit;
    }
    sh_script_refuse(L, "\"%s\" needs a button name or bitmask", call);
    return 0;
}

static int cmd_held(lua_State *L)
{
    uint32_t bit = check_btn_arg(L, 2, "cmd:held");
    uint32_t cur;
    lua_getfield(L, 1, "buttons");
    cur = (uint32_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    lua_pushboolean(L, (cur & bit) != 0);
    return 1;
}

static int cmd_set_button(lua_State *L)
{
    uint32_t bit = check_btn_arg(L, 2, "cmd:set_button");
    uint32_t cur;
    lua_getfield(L, 1, "buttons");
    cur = (uint32_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    lua_pushinteger(L, (lua_Integer)(cur | bit));
    lua_setfield(L, 1, "buttons");
    return 0;
}

static int cmd_clear_button(lua_State *L)
{
    uint32_t bit = check_btn_arg(L, 2, "cmd:clear_button");
    uint32_t cur;
    lua_getfield(L, 1, "buttons");
    cur = (uint32_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    lua_pushinteger(L, (lua_Integer)(cur & ~bit));
    lua_setfield(L, 1, "buttons");
    return 0;
}

static int cmd_clear_move(lua_State *L)
{
    lua_pushinteger(L, 0); lua_setfield(L, 1, "forward");
    lua_pushinteger(L, 0); lua_setfield(L, 1, "right");
    lua_pushinteger(L, 0); lua_setfield(L, 1, "up");
    return 0;
}

typedef struct ucmd_hook_ctx {
    sh_script_handle ply_h;
    int forward, right, up;
    uint32_t buttons;
    int inhibited;
} ucmd_hook_ctx;

static int push_ucmd(lua_State *L, void *raw)
{
    ucmd_hook_ctx *c = (ucmd_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_newtable(L);
    lua_pushinteger(L, c->forward);   lua_setfield(L, -2, "forward");
    lua_pushinteger(L, c->right);     lua_setfield(L, -2, "right");
    lua_pushinteger(L, c->up);        lua_setfield(L, -2, "up");
    lua_pushinteger(L, (lua_Integer)c->buttons); lua_setfield(L, -2, "buttons");
    lua_pushboolean(L, c->inhibited); lua_setfield(L, -2, "inhibited");
    lua_pushcfunction(L, cmd_held);         lua_setfield(L, -2, "held");
    lua_pushcfunction(L, cmd_set_button);   lua_setfield(L, -2, "set_button");
    lua_pushcfunction(L, cmd_set_button);   lua_setfield(L, -2, "set");
    lua_pushcfunction(L, cmd_clear_button); lua_setfield(L, -2, "clear_button");
    lua_pushcfunction(L, cmd_clear_button); lua_setfield(L, -2, "clear");
    lua_pushcfunction(L, cmd_clear_move);   lua_setfield(L, -2, "clear_move");
    /* Keep reference in registry slot so consume_ucmd reads mutations back even if handler returns nil */
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, "sh.player.cur_cmd");
    return 2;
}

static int consume_ucmd(lua_State *L, int base, int nret, void *raw)
{
    ucmd_hook_ctx *c = (ucmd_hook_ctx *)raw;
    (void)base; (void)nret;
    if (lua_getfield(L, LUA_REGISTRYINDEX, "sh.player.cur_cmd") == LUA_TTABLE) {
        lua_getfield(L, -1, "forward");   c->forward   = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "right");     c->right     = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "up");        c->up        = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "buttons");   c->buttons   = (uint32_t)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "inhibited"); c->inhibited = lua_toboolean(L, -1); lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return 0; /* run all input hooks in chain */
}

void sh_script_player_dispatch_ucmd(uint64_t ply_h, int *forward, int *right, int *up,
                                    uint32_t *buttons, int *inhibited)
{
    ucmd_hook_ctx ctx;
    if (!ply_h || !sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_INPUT)) return;
    ctx.ply_h     = (sh_script_handle)ply_h;
    ctx.forward   = forward   ? *forward   : 0;
    ctx.right     = right     ? *right     : 0;
    ctx.up        = up        ? *up        : 0;
    ctx.buttons   = buttons   ? *buttons   : 0;
    ctx.inhibited = inhibited ? *inhibited : 0;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_INPUT, push_ucmd, consume_ucmd, &ctx);
    if (forward)   *forward   = ctx.forward;
    if (right)     *right     = ctx.right;
    if (up)        *up        = ctx.up;
    if (buttons)   *buttons   = ctx.buttons;
    if (inhibited) *inhibited = ctx.inhibited;
}

void sh_script_player_reset(void)
{
    /* No cross-map player overrides persist past map end. */
}

void sh_script_player_register(void)
{
    if (g_player_registered) return;
    g_player_registered = 1;
    sh_script_api_add(SH_SCRIPT_API_METHOD, "add_impulse", l_add_impulse);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_gravity", l_set_gravity);
    sh_script_api_register_gravity(1, l_gravity);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "water_level", l_water_level);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_water_level", l_set_water_level);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "move_type", l_move_type);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_move_type", l_set_move_type);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "is_crouching", l_is_crouching);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "is_on_ground", l_is_on_ground);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "view_angles", l_view_angles);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_view_angles", l_set_view_angles);
    sh_script_api_add_closer(sh_script_player_reset);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void (*filter_ucmd_fn)(void *player, uint8_t *cmd);
typedef unsigned char (*phys_eval_fn)(void *phys, int dt_ms, int end_ms);
typedef void (*set_lin_vel_fn)(void *phys, const float vel[3], int id);
typedef void (*set_gravity_fn)(void *phys, const float g[3]);
typedef void (*apply_impulse_fn)(void *phys, int id, const float point[3], const float impulse[3]);

static filter_ucmd_fn   g_fn_filter;
static phys_eval_fn     g_fn_eval;
static set_lin_vel_fn   g_fn_set_vel;
static set_gravity_fn   g_fn_set_grav;
static apply_impulse_fn g_fn_impulse;

static void *g_tramp_filter;
static void *g_tramp_eval;
static int   g_filter_hooked;
static int   g_eval_hooked;
static uint32_t g_phys_off;
static int      g_phys_off_tried;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static uint32_t player_phys_offset(void)
{
    if (!g_phys_off_tried) {
        const sh_rf_host *h = sh_script_reflect_host();
        sh_rf_field f;
        g_phys_off_tried = 1;
        if (h && sh_rf_find_field(h, "idPlayer", "physicsObj", &f)) g_phys_off = f.offset;
        else g_phys_off = 0x14E58u; /* verified build 13954591 fallback */
    }
    return g_phys_off;
}

static uint8_t *phys_of(void *player)
{
    uint32_t off = player_phys_offset();
    return (player && off) ? ((uint8_t *)player + off) : NULL;
}

static sh_script_handle handle_for_player(void *player)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t sid;
    sh_script_handle h;
    if (!player || !e || !e->spawn_id) return 0;
    sid = e->spawn_id(player);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    h = sh_script_handles_find(sid, NULL);
    return h ? h : sh_script_handles_ref(sid);
}

static int pe_add_impulse(void *player, const float impulse[3])
{
    uint8_t *phys = phys_of(player);
    float origin[3] = { 0, 0, 0 };
    if (!phys || !g_fn_impulse) return 0;
    __try {
        memcpy(origin, phys + SH_PHYS_ORIGIN_OFF, sizeof origin);
        g_fn_impulse(phys, 0, origin, impulse);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_velocity(void *player, const float vel[3])
{
    uint8_t *phys = phys_of(player);
    if (!phys || !g_fn_set_vel) return 0;
    __try { g_fn_set_vel(phys, vel, 0); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_get_velocity(void *player, float out[3])
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { memcpy(out, phys + SH_PHYS_VELOCITY_OFF, sizeof(float) * 3); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_gravity_vec(void *player, const float g[3])
{
    uint8_t *phys = phys_of(player);
    if (!phys || !g_fn_set_grav) return 0;
    __try { g_fn_set_grav(phys, g); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_gravity_scale(void *player, float scale)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *(float *)(phys + SH_PHYS_GRAVITY_SCALE_OFF) = scale; return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_get_gravity(void *player, float vec_out[3], float *scale_out)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try {
        memcpy(vec_out, phys + SH_PHYS_GRAVITY_VEC_OFF, sizeof(float) * 3);
        *scale_out = *(const float *)(phys + SH_PHYS_GRAVITY_SCALE_OFF);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_get_water_level(void *player, float *out)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *out = *(const float *)(phys + SH_PHYS_WATER_LEVEL_OFF); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_water_level(void *player, float level)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *(float *)(phys + SH_PHYS_WATER_LEVEL_OFF) = level; return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_get_move_type(void *player, int *out)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *out = *(const int *)(phys + SH_PHYS_MOVE_TYPE_OFF); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_move_type(void *player, int mode)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *(int *)(phys + SH_PHYS_MOVE_TYPE_OFF) = mode; return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_is_crouching(void *player, int *out)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *out = (*(const uint32_t *)(phys + SH_PHYS_MOVE_FLAGS_OFF) & 1u) != 0; return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_is_on_ground(void *player, int *out)
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { *out = *(const uint8_t *)(phys + SH_PHYS_WALKING_OFF) != 0; return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_get_view_angles(void *player, float out[3])
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { memcpy(out, phys + SH_PHYS_VIEW_ANGLES_OFF, sizeof(float) * 3); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_view_angles(void *player, const float ang[3])
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { memcpy(phys + SH_PHYS_VIEW_ANGLES_OFF, ang, sizeof(float) * 3); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

/* ---- FilterUserCmd detour -> on.player_input(player, cmd) ---- */

static int clamp_i8(int v) { return v < -127 ? -127 : (v > 127 ? 127 : v); }

static void detour_filter_ucmd(void *player, uint8_t *cmd)
{
    ((filter_ucmd_fn)g_tramp_filter)(player, cmd);
    if (!cmd || !sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_INPUT)) return;
    {
        sh_script_handle ply_h = handle_for_player(player);
        int forward = 0, right = 0, up = 0, inhibited = 0;
        uint32_t buttons = 0;
        if (!ply_h) return;
        __try {
            forward   = (int)(int8_t)cmd[SH_UCMD_FORWARD_OFF];
            right     = (int)(int8_t)cmd[SH_UCMD_RIGHT_OFF];
            up        = (int)(int8_t)cmd[SH_UCMD_UP_OFF];
            buttons   = *(const uint32_t *)(cmd + SH_UCMD_BUTTONS_OFF);
            inhibited = cmd[SH_UCMD_INHIBITED_OFF] != 0;
        } __except (av_only(GetExceptionCode())) { return; }
        sh_script_player_dispatch_ucmd(ply_h, &forward, &right, &up, &buttons, &inhibited);
        __try {
            cmd[SH_UCMD_FORWARD_OFF]   = (uint8_t)(int8_t)clamp_i8(forward);
            cmd[SH_UCMD_RIGHT_OFF]     = (uint8_t)(int8_t)clamp_i8(right);
            cmd[SH_UCMD_UP_OFF]        = (uint8_t)(int8_t)clamp_i8(up);
            *(uint32_t *)(cmd + SH_UCMD_BUTTONS_OFF) = buttons;
            cmd[SH_UCMD_INHIBITED_OFF] = (uint8_t)(inhibited ? 1 : 0);
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }
}

/* ---- idPhysics_Player::Evaluate detour -> on.player_move(player, move) ---- */

typedef struct move_hook_ctx {
    sh_script_handle ply_h;
    int dt_ms;
    int override_move;
} move_hook_ctx;

static int push_move(lua_State *L, void *raw)
{
    move_hook_ctx *c = (move_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_newtable(L);
    lua_pushnumber(L, (double)c->dt_ms * 0.001);
    lua_setfield(L, -2, "dt");
    return 2;
}

static int consume_move(lua_State *L, int base, int nret, void *raw)
{
    move_hook_ctx *c = (move_hook_ctx *)raw;
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && lua_toboolean(L, base)) {
        c->override_move = 1;
        return 1;
    }
    return 0;
}

static unsigned char detour_phys_eval(void *phys, int dt_ms, int end_ms)
{
    phys_eval_fn orig = (phys_eval_fn)g_tramp_eval;
    if (phys && sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_MOVE)) {
        uint32_t off = player_phys_offset();
        void *player = (uint8_t *)phys - off;
        if (off && sh_script_api_kind(player) == SH_SCRIPT_KIND_PLAYER) {
            move_hook_ctx ctx;
            ctx.ply_h = handle_for_player(player);
            ctx.dt_ms = dt_ms;
            ctx.override_move = 0;
            if (ctx.ply_h) {
                sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_MOVE, push_move, consume_move, &ctx);
                if (ctx.override_move) return 1;
            }
        }
    }
    return orig(phys, dt_ms, end_ms);
}

static void want_input_hook(void)
{
    if (g_filter_hooked || !g_fn_filter) return;
    g_tramp_filter = hook_prepare((void *)g_fn_filter, (void *)detour_filter_ucmd, SH_PLAYER_FILTER_CMD_STOLEN);
    if (g_tramp_filter && hook_commit(g_tramp_filter) == B2_PATCH_OK) {
        g_filter_hooked = 1;
        backend_log("SCRIPTS: player input hook (FilterUserCmd) installed");
    } else if (g_tramp_filter) {
        hook_unpatch(g_tramp_filter);
        g_tramp_filter = NULL;
    }
}

static void want_move_hook(void)
{
    if (g_eval_hooked || !g_fn_eval) return;
    g_tramp_eval = hook_prepare_rip_load((void *)g_fn_eval, (void *)detour_phys_eval,
                                         SH_PLAYER_EVAL_STOLEN, SH_PLAYER_EVAL_RIP_LOAD);
    if (g_tramp_eval && hook_commit(g_tramp_eval) == B2_PATCH_OK) {
        g_eval_hooked = 1;
        backend_log("SCRIPTS: player movement hook (idPhysics_Player::Evaluate) installed");
    } else if (g_tramp_eval) {
        hook_unpatch(g_tramp_eval);
        g_tramp_eval = NULL;
    }
}

static const sh_script_player_engine k_player_engine = {
    pe_add_impulse, pe_set_velocity, pe_get_velocity,
    pe_set_gravity_vec, pe_set_gravity_scale, pe_get_gravity,
    pe_get_water_level, pe_set_water_level,
    pe_get_move_type, pe_set_move_type,
    pe_is_crouching, pe_is_on_ground,
    pe_get_view_angles, pe_set_view_angles
};

int sh_script_player_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_PLAYER_SIGNATURES[SH_PLAYER_SIG_FILTER_USERCMD], &r) == SIG_OK)
        g_fn_filter = (filter_ucmd_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_PLAYER_SIGNATURES[SH_PLAYER_SIG_PHYSICS_EVALUATE], &r) == SIG_OK)
        g_fn_eval = (phys_eval_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_PLAYER_SIGNATURES[SH_PLAYER_SIG_SET_LIN_VEL], &r) == SIG_OK)
        g_fn_set_vel = (set_lin_vel_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_PLAYER_SIGNATURES[SH_PLAYER_SIG_SET_GRAVITY], &r) == SIG_OK)
        g_fn_set_grav = (set_gravity_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_PLAYER_SIGNATURES[SH_PLAYER_SIG_APPLY_IMPULSE], &r) == SIG_OK)
        g_fn_impulse = (apply_impulse_fn)r.addr;
    sh_script_player_set_engine(&k_player_engine);
    sh_script_player_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_PLAYER_INPUT, want_input_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_PLAYER_MOVE, want_move_hook);
    return (g_fn_filter && g_fn_eval) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
