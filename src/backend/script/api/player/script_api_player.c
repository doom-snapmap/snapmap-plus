/* script_api_player.c -- Player Input, Player Physics, native 3D WaterMove
 * swimming, impulses, gravity, and movement-mode API for the DOOM 2016 Engine
 * API. Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_player.h"
#include "../../script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#include "../../../cheatkeep.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../script_api_reflect.h"
#include "../../script_hooks.h"
#include "../../script_hook_sites.h"
#endif

static const sh_script_player_engine *g_pe;
static int g_player_registered;

#define SH_PLAYER_3P_MAX_SLOTS 16
#define SH_PI 3.14159265358979323846

typedef struct player_3p_slot {
    int      in_use;
    uint32_t spawn_id;
    void    *last_player;
    int      playing;
    int      root_motion;
    int      has_yaw;
    int      explicit_yaw;
    int      loop;
    float    yaw_deg;
    int      start_ms;
    int      duration_ms;
    uint32_t extra_flags;
    char     anim[128];
    int      has_saved_body;
    uint32_t saved_flags;
    uint8_t  saved_enabled;
} player_3p_slot;

static player_3p_slot g_3p_slots[SH_PLAYER_3P_MAX_SLOTS];
static volatile int   g_3p_active_count;

typedef struct player_kick_slot {
    int      in_use;
    int      active;
    uint32_t spawn_id;
    float    pitch;
    float    yaw;
    float    roll;
    float    fov;
} player_kick_slot;

static player_kick_slot g_kick_slots[SH_PLAYER_3P_MAX_SLOTS];
static volatile int     g_kick_active_count;

int sh_script_player_blend_frames(double blend_sec)
{
    double frames;
    if (!isfinite(blend_sec) || blend_sec <= 0.0) return 0;
    frames = floor(blend_sec * 60.0 + 0.5);
    if (frames > 32767.0) frames = 32767.0;
    return (int)frames;
}

void sh_script_player_yaw_axis(float yaw_deg, float axis_out[9])
{
    double rad = (double)yaw_deg * (SH_PI / 180.0);
    double cy = cos(rad), sy = sin(rad);
    if (!axis_out) return;
    axis_out[0] = (float)cy;   axis_out[1] = (float)sy;  axis_out[2] = 0.0f;
    axis_out[3] = (float)(-sy); axis_out[4] = (float)cy; axis_out[5] = 0.0f;
    axis_out[6] = 0.0f;        axis_out[7] = 0.0f;       axis_out[8] = 1.0f;
}

void sh_script_player_yaw_quat(float yaw_deg, float quat_out[4])
{
    double half = (double)yaw_deg * (SH_PI / 360.0);
    if (!quat_out) return;
    quat_out[0] = 0.0f;
    quat_out[1] = 0.0f;
    quat_out[2] = (float)sin(half);
    quat_out[3] = (float)cos(half);
}

static void recompute_3p_active(void)
{
    int i, n = 0;
    for (i = 0; i < SH_PLAYER_3P_MAX_SLOTS; i++) {
        if (g_3p_slots[i].in_use && (g_3p_slots[i].playing || g_3p_slots[i].has_yaw)) n++;
    }
    g_3p_active_count = n;
}

static uint32_t spawn_id_of_player(void *player)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!player || !e || !e->spawn_id) return SH_SCRIPT_SPAWN_ID_NONE;
    return e->spawn_id(player);
}

static player_3p_slot *find_3p_slot(void *player, int create)
{
    uint32_t sid = spawn_id_of_player(player);
    int i, free_idx = -1;
    if (!player) return NULL;
    for (i = 0; i < SH_PLAYER_3P_MAX_SLOTS; i++) {
        if (g_3p_slots[i].in_use) {
            if (sid != SH_SCRIPT_SPAWN_ID_NONE && g_3p_slots[i].spawn_id == sid) {
                g_3p_slots[i].last_player = player;
                return &g_3p_slots[i];
            }
            if (sid == SH_SCRIPT_SPAWN_ID_NONE && g_3p_slots[i].last_player == player) {
                return &g_3p_slots[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create || free_idx < 0) return NULL;
    memset(&g_3p_slots[free_idx], 0, sizeof g_3p_slots[free_idx]);
    g_3p_slots[free_idx].in_use = 1;
    g_3p_slots[free_idx].spawn_id = sid;
    g_3p_slots[free_idx].last_player = player;
    g_3p_slots[free_idx].duration_ms = -1;
    return &g_3p_slots[free_idx];
}

int sh_script_player_crouch_state(void *player, int *value)
{
    return g_pe && g_pe->is_crouching && g_pe->is_crouching(player, value);
}

int sh_script_player_ground_speed(void *player, int *ground, float *speed)
{
    float v[3];
    if (!g_pe || !g_pe->is_on_ground || !g_pe->get_velocity ||
        !g_pe->is_on_ground(player, ground) || !g_pe->get_velocity(player, v)) return 0;
    *speed = sqrtf(v[0] * v[0] + v[1] * v[1]);
    return isfinite(*speed);
}

void sh_script_player_set_engine(const sh_script_player_engine *engine)
{
    g_pe = engine;
    sh_script_api_set_player_velocity(engine ? engine->get_velocity : NULL,
                                      engine ? engine->set_velocity : NULL);
}

/* Every member of the engine's usercmdButton_t (it names some bits twice or three times), and the product's
 * plain names for five of them: PRIMARY, MELEE, SECONDARY, RELOAD, EQUIPMENT. */
static const struct { const char *name; uint32_t bit; } k_buttons[] = {
    { "ATTACK1",       0x00000001u }, { "PRIMARY",       0x00000001u },
    { "ATTACK2",       0x00000002u }, { "MELEE",         0x00000002u },
    { "ALTFIRE",       0x00000004u }, { "SECONDARY",     0x00000004u },
    { "USE",           0x00000008u },
    { "ZOOM",          0x00000010u },
    { "SPRINT",        0x00000020u }, { "OBJECTIVES",    0x00000020u },
    { "CHANGEWEAPON",  0x00000040u },
    { "RELOAD",        0x00000080u }, { "WEAP_RELOAD",   0x00000080u },
    { "MP_SCOREBOARD", 0x00000080u },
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
    { "QUICK_0",       0x00800000u }, { "TAUNT_0",       0x00800000u },
    { "QUICK_1",       0x01000000u }, { "TAUNT_1",       0x01000000u },
    { "QUICK_2",       0x02000000u }, { "TAUNT_2",       0x02000000u },
    { "QUICK_3",       0x04000000u }, { "TAUNT_3",       0x04000000u },
    { "WEAP_SIDEARM",  0x04000000u },
    { "NEXT_QUICK_ITEM",  0x08000000u },
    { "PREV_QUICK_ITEM",  0x10000000u },
    { "INVENTORY",        0x20000000u },
    { "ACTIVATE_ABILITY", 0x40000000u },
    { "MOVEUP",           0x80000000u },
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

int sh_script_player_key_vk(const char *name)
{
    if (!name || !name[0]) return 0;
    if (!_strnicmp(name, "KEY_", 4)) name += 4;
    if (!_stricmp(name, "SHIFT"))    return 0x10; /* VK_SHIFT */
    if (!_stricmp(name, "LSHIFT"))   return 0xA0; /* VK_LSHIFT */
    if (!_stricmp(name, "RSHIFT"))   return 0xA1; /* VK_RSHIFT */
    if (!_stricmp(name, "CTRL") || !_stricmp(name, "CONTROL")) return 0x11; /* VK_CONTROL */
    if (!_stricmp(name, "LCTRL"))    return 0xA2; /* VK_LCONTROL */
    if (!_stricmp(name, "RCTRL"))    return 0xA3; /* VK_RCONTROL */
    if (!_stricmp(name, "ALT") || !_stricmp(name, "MENU")) return 0x12; /* VK_MENU */
    if (!_stricmp(name, "LALT"))     return 0xA4; /* VK_LMENU */
    if (!_stricmp(name, "RALT"))     return 0xA5; /* VK_RMENU */
    if (!_stricmp(name, "CAPS") || !_stricmp(name, "CAPSLOCK")) return 0x14; /* VK_CAPITAL */
    if (!_stricmp(name, "SPACE"))    return 0x20; /* VK_SPACE */
    if (!_stricmp(name, "TAB"))      return 0x09; /* VK_TAB */
    if (name[1] == '\0') {
        unsigned char c = (unsigned char)name[0];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return (int)c;
    }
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

static void *check_player_or_demon(lua_State *L, int arg, const char *call)
{
    void *ent = sh_script_api_entity(L, arg, call, NULL);
    int k;
    if (!ent) return NULL;
    k = (int)sh_script_api_kind(ent);
    if (k != SH_SCRIPT_KIND_PLAYER && k != SH_SCRIPT_KIND_DEMON_PLAYER) return NULL;
    return ent;
}

#define PLAYER_SLOTS 64 /* Players occupy the first entity slots. */

static int l_players(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    int num, n = 0;
    int alive = -1, local_only = 0;
    if (!lua_isnoneornil(L, 1)) {
        if (!lua_istable(L, 1)) return sh_script_refuse(L, "player.all needs an options table");
        lua_getfield(L, 1, "alive");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1)) return sh_script_refuse(L, "player.all needs a boolean alive");
            alive = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "local_only");
        if (!lua_isnil(L, -1) && !lua_isboolean(L, -1))
            return sh_script_refuse(L, "player.all needs a boolean local_only");
        local_only = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    lua_newtable(L);
    if (!e || !e->slot_spawn_id || !e->resolve) return 1;
    for (num = 0; num < PLAYER_SLOTS && num < (e->slots ? e->slots() : PLAYER_SLOTS); num++) {
        uint32_t id = e->slot_spawn_id(num);
        void *ent;
        sh_script_handle h;
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        ent = e->resolve(id);
        if (sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER) continue;
        if (local_only && ent != sh_script_api_local_player()) continue;
        if (alive >= 0) {
            float cur, maximum;
            if (!sh_script_api_health(ent, &cur, &maximum) || (cur > 0) != alive) continue;
        }
        h = sh_script_api_handle_of(ent);
        if (!h) continue;
        sh_script_push_entity(L, h);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

static int l_local_player(lua_State *L)
{
    void *lp = sh_script_api_local_player();
    if (!lp || sh_script_api_kind(lp) != SH_SCRIPT_KIND_PLAYER) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, lp);
    return 1;
}

/* The timer and its flag form a pair. Keep the engine's original deadline,
 * so stopping a script never extends a pickup the player already had. */
typedef struct player_timer {
    uint32_t id;
    int used, enabled, end_ms;
} player_timer;
static player_timer g_timers[PLAYER_SLOTS];

static void restore_timers(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    int i;
    for (i = 0; i < PLAYER_SLOTS; ++i) {
        player_timer *t = &g_timers[i];
        if (t->used && e && e->resolve && g_pe && g_pe->set_invulnerability) {
            void *ply = e->resolve(t->id);
            int now;
            if (t->end_ms && sh_script_api_now_ms(&now) && t->end_ms < now)
                t->end_ms = t->enabled = 0;
            if (ply && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER)
                g_pe->set_invulnerability(ply, 0, t->enabled, t->end_ms);
        }
    }
    memset(g_timers, 0, sizeof g_timers);
}

static int l_is_invulnerable(lua_State *L)
{
    void *ply = check_player(L, 1, "is_invulnerable");
    int enabled, end_ms;
    if (ply && g_pe && g_pe->invulnerability && g_pe->invulnerability(ply, &enabled, &end_ms))
        lua_pushboolean(L, enabled);
    else lua_pushnil(L);
    return 1;
}

static int l_set_invulnerable(lua_State *L)
{
    void *ply = check_player(L, 1, "set_invulnerable");
    uint32_t id = spawn_id_of_player(ply);
    int enabled, now = 0, ok = 0;
    double seconds = 0;
    if (lua_isboolean(L, 2)) enabled = lua_toboolean(L, 2);
    else {
        seconds = sh_script_api_check_number(L, 2, "set_invulnerable", "seconds");
        if (!isfinite(seconds) || seconds < 0 || (seconds > 0 && seconds < 0.001))
            return sh_script_refuse(L, "set_invulnerable needs zero or at least one millisecond");
        enabled = seconds > 0;
        if (enabled && (!sh_script_api_now_ms(&now) || (float)seconds * 1000.0f >= INT_MAX - (double)now))
            return sh_script_refuse(L, "set_invulnerable needs a duration within the game clock");
    }
    if (ply && id != SH_SCRIPT_SPAWN_ID_NONE && g_pe && g_pe->invulnerability && g_pe->set_invulnerability) {
        player_timer *t = &g_timers[id % PLAYER_SLOTS];
        if (t->used && t->id != id) t->used = 0;
        if (t->used || g_pe->invulnerability(ply, &t->enabled, &t->end_ms)) {
            ok = g_pe->set_invulnerability(ply, (float)seconds, enabled, 0);
            if (ok) { t->used = 1; t->id = id; }
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

static int l_add_impulse(lua_State *L)
{
    void *ply = check_player_or_demon(L, 1, "add_impulse");
    float v[3];
    sh_script_api_check_vec(L, 2, "add_impulse", "impulse", v);
    int body = 0, has_point = 0;
    float point[3];
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_istable(L, 3)) return sh_script_refuse(L, "add_impulse needs an options table");
        lua_getfield(L, 3, "point");
        has_point = sh_script_api_opt_vec(L, -1, "add_impulse", "point", point);
        lua_pop(L, 1);
        lua_getfield(L, 3, "body");
        if (!lua_isnil(L, -1)) {
            double n = sh_script_api_check_number(L, -1, "add_impulse", "body");
            if (n < 0 || n > INT_MAX || n != floor(n)) return sh_script_refuse(L, "add_impulse needs a body index");
            body = (int)n;
        }
        lua_pop(L, 1);
    }
    lua_pushboolean(L, ply && g_pe && g_pe->add_impulse && g_pe->add_impulse(ply, v, body, has_point ? point : NULL));
    return 1;
}

static int l_set_gravity(lua_State *L)
{
    void *ply = check_player_or_demon(L, 1, "set_gravity");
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
    if (!lua_isnoneornil(L, 2)) return sh_script_refuse(L, "Use set_gravity to change gravity");
    ply = check_player_or_demon(L, 1, "gravity");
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
    void *ply = check_player_or_demon(L, 1, "water_level");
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
    void *ply = check_player_or_demon(L, 1, "set_water_level");
    double lvl = sh_script_api_check_number(L, 2, "set_water_level", "water level");
    if (lvl < 0.0) lvl = 0.0;
    if (lvl > 1.0) lvl = 1.0;
    lua_pushboolean(L, (ply && g_pe && g_pe->set_water_level) ? g_pe->set_water_level(ply, (float)lvl) : 0);
    return 1;
}

static int l_move_type(lua_State *L)
{
    void *ply = check_player_or_demon(L, 1, "move_type");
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
    void *ply = check_player_or_demon(L, 1, "set_move_type");
    const char *name = sh_script_api_check_text(L, 2, "set_move_type", "a movement mode", SH_SCRIPT_TEXT_ANY);
    int mode = sh_script_player_move_type_id(name);
    if (mode < 0)
        sh_script_refuse(L, "\"set_move_type\" does not know movement mode \"%s\"", name);
    /* Every other mode is the game's own choice from the player's state. */
    if (mode != SH_MOVE_TYPE_NORMAL && mode != SH_MOVE_TYPE_NOCLIP) { lua_pushboolean(L, 0); return 1; }
    lua_pushboolean(L, (ply && g_pe && g_pe->set_noclip) ? g_pe->set_noclip(ply, mode == SH_MOVE_TYPE_NOCLIP) : 0);
    return 1;
}

static int l_is_crouching(lua_State *L)
{
    void *ply = check_player_or_demon(L, 1, "is_crouching");
    int c = 0;
    if (ply && g_pe && g_pe->is_crouching) g_pe->is_crouching(ply, &c);
    lua_pushboolean(L, c != 0);
    return 1;
}

static int l_is_on_ground(lua_State *L)
{
    void *ply = check_player_or_demon(L, 1, "is_on_ground");
    int g = 0;
    if (ply && g_pe && g_pe->is_on_ground) g_pe->is_on_ground(ply, &g);
    lua_pushboolean(L, g != 0);
    return 1;
}

static int l_view_angles(lua_State *L)
{
    void *ply = check_player_or_demon(L, 1, "view_angles");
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
    void *ply = check_player_or_demon(L, 1, "set_view_angles");
    float a[3] = { 0, 0, 0 };
    if (lua_type(L, 2) == LUA_TTABLE) {
        static const char *const keys[] = { "pitch", "yaw", "roll" };
        for (int i = 0; i < 3; i++) {
            lua_getfield(L, 2, keys[i]);
            if (i != 2 || !lua_isnil(L, -1))
                a[i] = (float)sh_script_api_check_number(L, -1, "set_view_angles", keys[i]);
            lua_pop(L, 1);
        }
    } else {
        a[0] = (float)sh_script_api_check_number(L, 2, "set_view_angles", "pitch");
        a[1] = (float)sh_script_api_check_number(L, 3, "set_view_angles", "yaw");
        a[2] = lua_isnoneornil(L, 4) ? 0.0f : (float)sh_script_api_check_number(L, 4, "set_view_angles", "roll");
    }
    /* The game's own setViewAngles turns the player controller, which every movement update takes the view from. */
    {
        sh_script_earg angles = sh_script_earg_vec(a);
        int ok = 0;
        angles.type = 'a';
        if (ply) {
            if (sh_script_api_kind(ply) == SH_SCRIPT_KIND_DEMON_PLAYER) {
                void *owner = (g_pe && g_pe->demon_owner) ? g_pe->demon_owner(ply) : NULL;
                if (g_pe && g_pe->set_view_angles && g_pe->set_view_angles(ply, a)) ok = 1;
                if (owner && sh_script_api_event(owner, "setViewAngles", &angles, 1, NULL)) ok = 1;
            } else {
                ok = sh_script_api_event(ply, "setViewAngles", &angles, 1, NULL);
            }
        }
        lua_pushboolean(L, ok);
    }
    return 1;
}

static void recompute_kick_active(void)
{
    int i, n = 0;
    for (i = 0; i < SH_PLAYER_3P_MAX_SLOTS; i++) {
        if (g_kick_slots[i].in_use && g_kick_slots[i].active) n++;
    }
    g_kick_active_count = n;
}

static player_kick_slot *find_kick_slot(void *player, int create)
{
    uint32_t sid = spawn_id_of_player(player);
    const sh_script_engine *e = sh_script_api_engine();
    int i, free_idx = -1;
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return NULL;
    for (i = 0; i < SH_PLAYER_3P_MAX_SLOTS; i++) {
        player_kick_slot *slot = &g_kick_slots[i];
        if (slot->in_use && slot->spawn_id == sid) return slot;
        if (create && free_idx < 0 && (!slot->active || (e && e->resolve && !e->resolve(slot->spawn_id))))
            free_idx = i;
    }
    if (!create || free_idx < 0) return NULL;
    memset(&g_kick_slots[free_idx], 0, sizeof g_kick_slots[free_idx]);
    g_kick_slots[free_idx].in_use = 1;
    g_kick_slots[free_idx].spawn_id = sid;
    return &g_kick_slots[free_idx];
}

static float clamp_f(double v, float lo, float hi)
{
    if (v < (double)lo) return lo;
    if (v > (double)hi) return hi;
    return (float)v;
}

static int kick_owner(void *ply)
{
    return ply && (sh_script_realm() != SH_API_REALM_CLIENT || ply == sh_script_api_local_player());
}

static int l_view_kick(lua_State *L)
{
    void *ply = check_player(L, 1, "view_kick");
    float k[4] = { 0, 0, 0, 0 };
    if (!kick_owner(ply) || !g_pe || !g_pe->get_view_kick || !g_pe->get_view_kick(ply, k)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushnumber(L, k[0]); lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, k[1]); lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, k[2]); lua_setfield(L, -2, "roll");
    lua_pushnumber(L, k[3]); lua_setfield(L, -2, "fov");
    return 1;
}

static int l_set_view_kick(lua_State *L)
{
    void *ply = check_player(L, 1, "set_view_kick");
    double p = 0.0, y = 0.0, r = 0.0, fov = 0.0;
    int active = 0;
    if (lua_isnoneornil(L, 2)) {
        active = 0;
    } else if (lua_type(L, 2) == LUA_TTABLE) {
        lua_getfield(L, 2, "pitch");
        if (!lua_isnil(L, -1)) p = sh_script_api_check_number(L, -1, "set_view_kick", "pitch");
        lua_pop(L, 1);
        lua_getfield(L, 2, "yaw");
        if (!lua_isnil(L, -1)) y = sh_script_api_check_number(L, -1, "set_view_kick", "yaw");
        lua_pop(L, 1);
        lua_getfield(L, 2, "roll");
        if (!lua_isnil(L, -1)) r = sh_script_api_check_number(L, -1, "set_view_kick", "roll");
        lua_pop(L, 1);
        lua_getfield(L, 2, "fov");
        if (!lua_isnil(L, -1)) fov = sh_script_api_check_number(L, -1, "set_view_kick", "fov");
        lua_pop(L, 1);
        active = (p != 0.0 || y != 0.0 || r != 0.0 || fov != 0.0);
    } else {
        return sh_script_refuse(L, "set_view_kick needs an options table or nil");
    }
    if (!kick_owner(ply) || !g_pe || !g_pe->set_view_kick) {
        lua_pushboolean(L, 0);
        return 1;
    }
    {
        float fp = clamp_f(p, -89.0f, 89.0f);
        float fy = clamp_f(y, -89.0f, 89.0f);
        float fr = clamp_f(r, -89.0f, 89.0f);
        float ff = clamp_f(fov, -60.0f, 60.0f);
        player_kick_slot *slot = find_kick_slot(ply, active);
        if ((active && !slot) || !g_pe->set_view_kick(ply, active, fp, fy, fr, ff)) {
            lua_pushboolean(L, 0);
            return 1;
        }
        if (slot) {
            slot->active = active;
            slot->pitch  = active ? fp : 0.0f;
            slot->yaw    = active ? fy : 0.0f;
            slot->roll   = active ? fr : 0.0f;
            slot->fov    = active ? ff : 0.0f;
            recompute_kick_active();
        }
        lua_pushboolean(L, 1);
    }
    return 1;
}

static int l_play_third_person_anim(lua_State *L)
{
    void *ply = check_player(L, 1, "play_third_person_anim");
    sh_player_3p_anim_opts opts;
    int ok = 0;
    int now_ms = 0;
    player_3p_slot *slot;

    memset(&opts, 0, sizeof opts);
    opts.alias_id    = 0xFFFFu;
    opts.blend_in    = 4.0f / 60.0f;
    opts.rate        = 1.0f;
    opts.duration_ms = -1;

    if (lua_type(L, 2) == LUA_TNUMBER) {
        double v = sh_script_api_check_number(L, 2, "play_third_person_anim", "animation alias");
        if (v < 0.0 || v > 65534.0 || floor(v) != v)
            sh_script_refuse(L, "\"play_third_person_anim\" needs an alias index between 0 and 65534");
        opts.has_alias_id = 1;
        opts.alias_id = (uint16_t)v;
    } else {
        opts.anim = sh_script_api_check_text(L, 2, "play_third_person_anim", "an animation alias", SH_SCRIPT_TEXT_ANY);
        if (!opts.anim[0])
            sh_script_refuse(L, "\"play_third_person_anim\" needs a non-empty animation alias");
    }

    if (!lua_isnoneornil(L, 3)) {
        if (lua_type(L, 3) != LUA_TTABLE)
            sh_script_refuse(L, "\"play_third_person_anim\" needs an options table, got %s", luaL_typename(L, 3));

        lua_getfield(L, 3, "blend_in");
        if (!lua_isnil(L, -1)) {
            double b = sh_script_api_check_number(L, -1, "play_third_person_anim", "blend_in");
            if (b < 0.0) sh_script_refuse(L, "\"play_third_person_anim\" needs a non-negative blend_in");
            opts.blend_in = (float)b;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "rate");
        if (!lua_isnil(L, -1)) {
            double r = sh_script_api_check_number(L, -1, "play_third_person_anim", "rate");
            if (r <= 0.0) sh_script_refuse(L, "\"play_third_person_anim\" needs a positive rate");
            opts.rate = (float)r;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "loop");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1))
                sh_script_refuse(L, "\"play_third_person_anim\" needs loop as a boolean");
            opts.loop = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "duration");
        if (!lua_isnil(L, -1)) {
            double d = sh_script_api_check_number(L, -1, "play_third_person_anim", "duration");
            if (d < 0.0) sh_script_refuse(L, "\"play_third_person_anim\" needs a non-negative duration");
            opts.duration_ms = (int)floor(d * 1000.0 + 0.5);
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "root_motion");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1))
                sh_script_refuse(L, "\"play_third_person_anim\" needs root_motion as a boolean");
            opts.root_motion = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "yaw");
        if (!lua_isnil(L, -1)) {
            double y = sh_script_api_check_number(L, -1, "play_third_person_anim", "yaw");
            opts.has_yaw = 1;
            opts.yaw_deg = (float)y;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "flags");
        if (!lua_isnil(L, -1)) {
            double fl = sh_script_api_check_number(L, -1, "play_third_person_anim", "flags");
            if (fl < 0.0 || floor(fl) != fl)
                sh_script_refuse(L, "\"play_third_person_anim\" needs flags as a non-negative integer");
            opts.flags = (uint32_t)fl;
        }
        lua_pop(L, 1);
    }

    if (!ply || !g_pe || !g_pe->play_3p_anim) {
        lua_pushboolean(L, 0);
        return 1;
    }

    slot = find_3p_slot(ply, 1);
    if (slot) {
        if (!opts.has_yaw && slot->has_yaw) {
            opts.has_yaw = 1;
            opts.yaw_deg = slot->yaw_deg;
        }
    }

    ok = g_pe->play_3p_anim(ply, &opts);
    if (ok && slot) {
        sh_script_api_now_ms(&now_ms);
        slot->playing     = 1;
        slot->root_motion = opts.root_motion ? 1 : 0;
        slot->loop        = opts.loop ? 1 : 0;
        slot->start_ms    = now_ms;
        slot->duration_ms = opts.duration_ms;
        slot->extra_flags = opts.flags;
        if (opts.has_yaw) {
            slot->has_yaw = 1;
            slot->yaw_deg = opts.yaw_deg;
        }
        if (opts.anim) {
            strncpy_s(slot->anim, sizeof slot->anim, opts.anim, _TRUNCATE);
        } else {
            snprintf(slot->anim, sizeof slot->anim, "#%u", (unsigned)opts.alias_id);
        }
        recompute_3p_active();
    } else if (slot && !slot->playing && !slot->has_yaw) {
        slot->in_use = 0;
        recompute_3p_active();
    }

    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_stop_third_person_anim(lua_State *L)
{
    void *ply = check_player(L, 1, "stop_third_person_anim");
    double blend_out = 0.0;
    int ok = 0;
    player_3p_slot *slot;

    if (!lua_isnoneornil(L, 2)) {
        blend_out = sh_script_api_check_number(L, 2, "stop_third_person_anim", "blend_out");
        if (blend_out < 0.0)
            sh_script_refuse(L, "\"stop_third_person_anim\" needs a non-negative blend_out");
    }

    if (!ply) {
        lua_pushboolean(L, 0);
        return 1;
    }

    slot = find_3p_slot(ply, 0);
    if (g_pe && g_pe->stop_3p_anim)
        ok = g_pe->stop_3p_anim(ply, (float)blend_out);
    if (slot) {
        slot->playing     = 0;
        slot->root_motion = 0;
        slot->loop        = 0;
        slot->duration_ms = -1;
        slot->extra_flags = 0;
        slot->anim[0]     = '\0';
        if (!slot->explicit_yaw) {
            slot->has_yaw = 0;
            slot->yaw_deg = 0.0f;
        }
        if (!slot->has_yaw) slot->in_use = 0;
        recompute_3p_active();
    }

    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_third_person_anim_state(lua_State *L)
{
    void *ply = check_player(L, 1, "third_person_anim_state");
    sh_player_3p_anim_state st;
    player_3p_slot *slot;
    int now_ms = 0;

    if (!ply) {
        lua_pushnil(L);
        return 1;
    }

    memset(&st, 0, sizeof st);
    slot = find_3p_slot(ply, 0);
    if (slot) {
        st.playing     = slot->playing;
        st.root_motion = slot->root_motion;
        st.has_yaw     = slot->has_yaw;
        st.yaw_deg     = slot->yaw_deg;
        if (slot->anim[0]) strncpy_s(st.anim, sizeof st.anim, slot->anim, _TRUNCATE);
        if (slot->playing && sh_script_api_now_ms(&now_ms)) {
            int dt = now_ms - slot->start_ms;
            st.elapsed = dt > 0 ? (double)dt * 0.001 : 0.0;
        }
        if (slot->duration_ms > 0) st.duration = (double)slot->duration_ms * 0.001;
    }
    if (!st.has_yaw && g_pe && g_pe->get_view_angles) {
        float ang[3] = { 0, 0, 0 };
        if (g_pe->get_view_angles(ply, ang)) st.yaw_deg = ang[1];
    }
    if (g_pe && g_pe->get_3p_anim_state) {
        g_pe->get_3p_anim_state(ply, &st);
    }

    lua_newtable(L);
    lua_pushboolean(L, st.playing != 0);     lua_setfield(L, -2, "playing");
    lua_pushnumber(L, st.elapsed);           lua_setfield(L, -2, "elapsed");
    lua_pushnumber(L, st.duration);          lua_setfield(L, -2, "duration");
    lua_pushboolean(L, st.root_motion != 0); lua_setfield(L, -2, "root_motion");
    lua_pushnumber(L, st.yaw_deg);           lua_setfield(L, -2, "yaw");
    lua_pushboolean(L, st.has_yaw != 0);     lua_setfield(L, -2, "has_yaw");
    if (st.anim[0]) {
        lua_pushstring(L, st.anim);
        lua_setfield(L, -2, "anim");
    }
    return 1;
}

static int l_body_yaw(lua_State *L)
{
    void *ply = check_player(L, 1, "body_yaw");
    player_3p_slot *slot = ply ? find_3p_slot(ply, 0) : NULL;
    if (slot && slot->has_yaw) lua_pushnumber(L, slot->yaw_deg);
    else lua_pushnil(L);
    return 1;
}

static int l_set_body_yaw(lua_State *L)
{
    void *ply = check_player(L, 1, "set_body_yaw");
    double yaw = sh_script_api_check_number(L, 2, "set_body_yaw", "yaw");
    player_3p_slot *slot;
    int ok = 0;

    if (!ply || !g_pe || !g_pe->set_body_yaw) {
        lua_pushboolean(L, 0);
        return 1;
    }

    slot = find_3p_slot(ply, 1);
    ok = g_pe->set_body_yaw(ply, (float)yaw);
    if (ok && slot) {
        slot->has_yaw      = 1;
        slot->explicit_yaw = 1;
        slot->yaw_deg      = (float)yaw;
        recompute_3p_active();
    } else if (slot && !slot->playing && !slot->has_yaw) {
        slot->in_use = 0;
        recompute_3p_active();
    }

    lua_pushboolean(L, ok != 0);
    return 1;
}

static int l_clear_body_yaw(lua_State *L)
{
    void *ply = check_player(L, 1, "clear_body_yaw");
    player_3p_slot *slot;
    int ok = 0;

    if (!ply) {
        lua_pushboolean(L, 0);
        return 1;
    }

    slot = find_3p_slot(ply, 0);
    if (g_pe && g_pe->clear_body_yaw)
        ok = g_pe->clear_body_yaw(ply);
    if (slot) {
        slot->has_yaw      = 0;
        slot->explicit_yaw = 0;
        slot->yaw_deg      = 0.0f;
        if (!slot->playing) slot->in_use = 0;
        recompute_3p_active();
    }

    lua_pushboolean(L, ok != 0);
    return 1;
}

/* ---- cmd helper methods for on.before_player_input(ply, cmd) ---- */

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

static int cmd_button(lua_State *L)
{
    uint32_t mask = check_btn_arg(L, 2, "cmd:button");
    lua_getfield(L, 1, "buttons");
    lua_pushinteger(L, (uint32_t)lua_tointeger(L, -1) & mask);
    return 1;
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

static int cmd_pressed(lua_State *L)
{
    uint32_t bit = check_btn_arg(L, 2, "cmd:pressed");
    uint32_t mask;
    lua_getfield(L, 1, "pressed_buttons");
    mask = (uint32_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    lua_pushboolean(L, (mask & bit) != 0);
    return 1;
}

static int cmd_released(lua_State *L)
{
    uint32_t bit = check_btn_arg(L, 2, "cmd:released");
    uint32_t mask;
    lua_getfield(L, 1, "released_buttons");
    mask = (uint32_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    lua_pushboolean(L, (mask & bit) != 0);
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

static int     g_mod_sync_init;
static uint8_t g_last_sent_mod_mask;

static int local_vk_down(int vk)
{
    if (!g_pe || !g_pe->key_down) return 0;
    if (vk == 0x10) return (g_pe->key_down(0xA0) || g_pe->key_down(0xA1) || g_pe->key_down(0x10)) != 0;
    if (vk == 0x11) return (g_pe->key_down(0xA2) || g_pe->key_down(0xA3) || g_pe->key_down(0x11)) != 0;
    if (vk == 0x12) return (g_pe->key_down(0xA4) || g_pe->key_down(0xA5) || g_pe->key_down(0x12)) != 0;
    return g_pe->key_down(vk) != 0;
}

static uint8_t sample_local_mod_mask(void)
{
    uint8_t m = 0;
    if (!g_pe || !g_pe->key_down) return 0;
    if (g_pe->key_down(0xA0) || (!g_pe->key_down(0xA1) && g_pe->key_down(0x10))) m |= 0x01u; /* LSHIFT */
    if (g_pe->key_down(0xA1)) m |= 0x02u; /* RSHIFT */
    if (g_pe->key_down(0xA2) || (!g_pe->key_down(0xA3) && g_pe->key_down(0x11))) m |= 0x04u; /* LCTRL */
    if (g_pe->key_down(0xA3)) m |= 0x08u; /* RCTRL */
    if (g_pe->key_down(0xA4) || (!g_pe->key_down(0xA5) && g_pe->key_down(0x12))) m |= 0x10u; /* LALT */
    if (g_pe->key_down(0xA5)) m |= 0x20u; /* RALT */
    return m;
}

static int mod_mask_matches_vk(uint8_t mask, int vk)
{
    switch (vk) {
    case 0x10: return (mask & 0x03u) != 0; /* SHIFT */
    case 0xA0: return (mask & 0x01u) != 0; /* LSHIFT */
    case 0xA1: return (mask & 0x02u) != 0; /* RSHIFT */
    case 0x11: return (mask & 0x0Cu) != 0; /* CTRL */
    case 0xA2: return (mask & 0x04u) != 0; /* LCTRL */
    case 0xA3: return (mask & 0x08u) != 0; /* RCTRL */
    case 0x12: return (mask & 0x30u) != 0; /* ALT */
    case 0xA4: return (mask & 0x10u) != 0; /* LALT */
    case 0xA5: return (mask & 0x20u) != 0; /* RALT */
    default:   return 0;
    }
}

void sh_script_player_sync_client_mods(void)
{
    uint8_t mask;
    if (sh_script_realm() != SH_API_REALM_CLIENT) return;
    mask = sample_local_mod_mask();
    if (!g_mod_sync_init) {
        g_mod_sync_init = 1;
        g_last_sent_mod_mask = mask;
        if (mask == 0) return;
    } else if (mask == g_last_sent_mod_mask) {
        return;
    }
    if (sh_script_api_net_send_input_mods(mask))
        g_last_sent_mod_mask = mask;
}

static int cmd_key_held(lua_State *L)
{
    const char *name = luaL_checkstring(L, 2);
    int vk = sh_script_player_key_vk(name);
    int held = 0;
    sh_script_handle ply_h = 0;
    void *ply = NULL;
    if (!vk) sh_script_refuse(L, "\"cmd:key_held\" does not know key \"%s\"", name);
    if (lua_getfield(L, LUA_REGISTRYINDEX, "sh.player.cur_cmd_ply") == LUA_TNUMBER)
        ply_h = (sh_script_handle)lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (ply_h) ply = sh_script_handle_entity(ply_h);
    if (ply) {
        int has_lp = 0;
        void *lp = sh_script_api_local_player_ex(&has_lp);
        int is_local = 0;
        if (has_lp) {
            is_local = (lp != NULL && ply == lp);
        } else {
            uint8_t dummy = 0;
            is_local = !sh_script_api_net_remote_input_mods(ply, &dummy);
        }
        if (is_local) {
            held = local_vk_down(vk);
        } else {
            uint8_t rmask = 0;
            sh_script_api_net_ensure_recv();
            if (sh_script_api_net_remote_input_mods(ply, &rmask))
                held = mod_mask_matches_vk(rmask, vk);
        }
    }
    lua_pushboolean(L, held);
    return 1;
}

#define SH_PLAYER_INPUT_MAX_SLOTS 16

typedef struct player_input_slot {
    int      in_use;
    uint32_t key;
    uint32_t prev_buttons;
} player_input_slot;

static player_input_slot g_input_slots[SH_PLAYER_INPUT_MAX_SLOTS];

static uint32_t input_key_for_handle(uint64_t ply_h)
{
    void *ent = sh_script_handle_entity((sh_script_handle)ply_h);
    uint32_t sid = spawn_id_of_player(ent);
    return sid != SH_SCRIPT_SPAWN_ID_NONE ? sid : (uint32_t)ply_h;
}

static player_input_slot *find_input_slot(uint32_t key, int create)
{
    int i, free_idx = -1;
    for (i = 0; i < SH_PLAYER_INPUT_MAX_SLOTS; i++) {
        if (g_input_slots[i].in_use) {
            if (g_input_slots[i].key == key) return &g_input_slots[i];
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create || free_idx < 0) return NULL;
    g_input_slots[free_idx].in_use = 1;
    g_input_slots[free_idx].key = key;
    g_input_slots[free_idx].prev_buttons = 0u;
    return &g_input_slots[free_idx];
}

typedef struct ucmd_hook_ctx {
    sh_script_handle ply_h;
    int forward, right, up;
    uint32_t buttons;
    uint32_t pressed_buttons;
    uint32_t released_buttons;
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
    lua_pushinteger(L, (lua_Integer)c->buttons);          lua_setfield(L, -2, "buttons");
    lua_pushinteger(L, (lua_Integer)c->pressed_buttons);  lua_setfield(L, -2, "pressed_buttons");
    lua_pushinteger(L, (lua_Integer)c->released_buttons); lua_setfield(L, -2, "released_buttons");
    lua_pushboolean(L, c->inhibited); lua_setfield(L, -2, "inhibited");
    sh_script_api_fill(L, SH_API_NS_CMD);
    /* Keep reference in registry slot so consume_ucmd reads mutations back even if handler returns nil */
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, "sh.player.cur_cmd");
    lua_pushinteger(L, (lua_Integer)c->ply_h);
    lua_setfield(L, LUA_REGISTRYINDEX, "sh.player.cur_cmd_ply");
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
    lua_pushnil(L);
    lua_setfield(L, LUA_REGISTRYINDEX, "sh.player.cur_cmd_ply");
    return 0; /* run all input hooks in chain */
}

void sh_script_player_dispatch_ucmd(uint64_t ply_h, int *forward, int *right, int *up,
                                    uint32_t *buttons, int *inhibited)
{
    ucmd_hook_ctx ctx;
    uint32_t raw_buttons, prev = 0u;
    player_input_slot *islot;
    if (!ply_h || !sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_PLAYER_INPUT) || !sh_script_on_owner_thread()) return;
    if (sh_script_realm() != SH_API_REALM_CLIENT)
        sh_script_api_net_ensure_recv();
    raw_buttons = buttons ? *buttons : 0u;
    islot = find_input_slot(input_key_for_handle(ply_h), 1);
    if (islot) {
        prev = islot->prev_buttons;
        islot->prev_buttons = raw_buttons;
    }
    ctx.ply_h            = (sh_script_handle)ply_h;
    ctx.forward          = forward   ? *forward   : 0;
    ctx.right            = right     ? *right     : 0;
    ctx.up               = up        ? *up        : 0;
    ctx.buttons          = raw_buttons;
    ctx.pressed_buttons  = raw_buttons & ~prev;
    ctx.released_buttons = prev & ~raw_buttons;
    ctx.inhibited        = inhibited ? *inhibited : 0;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_PLAYER_INPUT, push_ucmd, consume_ucmd, &ctx);
    if (forward)   *forward   = ctx.forward;
    if (right)     *right     = ctx.right;
    if (up)        *up        = ctx.up;
    if (buttons)   *buttons   = ctx.buttons;
    if (inhibited) *inhibited = ctx.inhibited;
}

void sh_script_player_3p_reset(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    int i;
    for (i = 0; i < SH_PLAYER_3P_MAX_SLOTS; i++) {
        player_3p_slot *slot = &g_3p_slots[i];
        void *ply = NULL;
        if (!slot->in_use) continue;
        if (e && e->resolve && slot->spawn_id != SH_SCRIPT_SPAWN_ID_NONE)
            ply = e->resolve(slot->spawn_id);
        if (ply && g_pe) {
            if (slot->playing && g_pe->stop_3p_anim)
                g_pe->stop_3p_anim(ply, 0.0f);
            if (slot->has_yaw && g_pe->clear_body_yaw)
                g_pe->clear_body_yaw(ply);
        }
    }
    memset(g_3p_slots, 0, sizeof g_3p_slots);
    g_3p_active_count = 0;
    if (g_pe && g_pe->reset_3p)
        g_pe->reset_3p();
}

void sh_script_player_kick_reset(void)
{
    memset(g_kick_slots, 0, sizeof g_kick_slots);
    g_kick_active_count = 0;
    if (g_pe && g_pe->reset_view_kick)
        g_pe->reset_view_kick();
}

typedef struct player_dispatch {
    int kind, cancel;
    const sh_player_event *event;
} player_dispatch;

static int push_player_event(lua_State *L, void *raw)
{
    const player_dispatch *d = raw;
    const sh_player_event *ev = d->event;
    const sh_script_engine *e = sh_script_api_engine();
    float position[3];
    sh_script_api_push_engine_entity(L, ev->player);
    switch (d->kind) {
    case SH_SCRIPT_HOOK_PLAYER_JUMP:
        return 1;
    case SH_SCRIPT_HOOK_PLAYER_SPAWN:
        lua_createtable(L, 0, 3);
        if (ev->flag_a >= 0) {
            lua_pushboolean(L, ev->flag_a);
            lua_setfield(L, -2, "flag");
        }
        lua_pushboolean(L, ev->first); lua_setfield(L, -2, "first");
        lua_pushinteger(L, ev->count); lua_setfield(L, -2, "count");
        if (e && e->origin && e->origin(ev->player, position)) {
            sh_script_api_push_vec(L, position);
            lua_setfield(L, -2, "position");
        }
        return 2;
    case SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT:
    case SH_SCRIPT_HOOK_PLAYER_EQUIPMENT:
    case SH_SCRIPT_HOOK_PLAYER_INVENTORY:
        lua_pushstring(L, ev->item);
        lua_pushstring(L, ev->action);
        if (d->kind != SH_SCRIPT_HOOK_PLAYER_INVENTORY) return 3;
        if (ev->flag_a < 0) return 3;
        lua_pushinteger(L, ev->count);
        lua_pushboolean(L, ev->flag_a);
        lua_pushboolean(L, ev->flag_b);
        return 6;
    default:
        sh_script_api_push_engine_entity(L, ev->other);
        if (d->kind == SH_SCRIPT_HOOK_SYNC_END) {
            lua_pushboolean(L, ev->flag_a);
            lua_pushboolean(L, ev->flag_b);
            sh_script_api_push_engine_entity(L, ev->sync);
            return 5;
        }
        if (d->kind == SH_SCRIPT_HOOK_SYNC_START) {
            sh_script_api_push_engine_entity(L, ev->sync);
            return 3;
        }
        return 2;
    }
}

static int consume_player_event(lua_State *L, int first, int count, void *raw)
{
    player_dispatch *d = raw;
    d->cancel = count > 0 && lua_isboolean(L, first) && !lua_toboolean(L, first);
    return d->cancel;
}

int sh_script_player_event(int kind, const sh_player_event *event)
{
    player_dispatch d = { kind, 0, event };
    if (!event || !event->player || !sh_script_on_owner_thread() ||
        sh_script_realm() == SH_API_REALM_CLIENT || !sh_script_hook_active(kind)) return 0;
    sh_script_hook_dispatch_on(kind, event->player, push_player_event, consume_player_event, &d);
    return d.cancel;
}

/* A loadout with an indexed list already emits use events from
 * UseEquipmentItem. SnapMap instead commits quick items in ThrowItem. */
int sh_script_player_throw_event(void *player, const char *item, int indexed_count, int before)
{
    sh_player_event ev = {player, NULL, item, "use"};
    if (!item || indexed_count != 0) return 0;
    return sh_script_player_event(before ? SH_SCRIPT_HOOK_BEFORE_PLAYER_EQUIPMENT :
                                  SH_SCRIPT_HOOK_PLAYER_EQUIPMENT, &ev);
}

#include "../../../player_skin.h"
#ifndef SH_SCRIPT_PURE
#include "script_player_lifecycle.h"
#endif

static uint32_t g_possessed_players[PLAYER_SLOTS];

static void track_possessed_player(void *player, int active)
{
    uint32_t sid = spawn_id_of_player(player);
    int i, free_idx = -1;
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return;
    for (i = 0; i < PLAYER_SLOTS; i++) {
        if (g_possessed_players[i] == sid) {
            if (!active) g_possessed_players[i] = 0;
            return;
        }
        if (g_possessed_players[i] == 0 && free_idx < 0) free_idx = i;
    }
    if (active && free_idx >= 0) g_possessed_players[free_idx] = sid;
}

static void revert_possessed_players(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    int i;
    for (i = 0; i < PLAYER_SLOTS; i++) {
        uint32_t sid = g_possessed_players[i];
        void *ply;
        if (!sid) continue;
        g_possessed_players[i] = 0;
        if (e && e->resolve && g_pe && g_pe->revert_demon) {
            ply = e->resolve(sid);
            if (ply && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER)
                (void)g_pe->revert_demon(ply);
        }
    }
}

void sh_script_player_reset(void)
{
    /* Clear all scripted 3P clip, root-motion, decoupled body-yaw, weapon-kick overrides,
     * active playable-demon possessions, and per-player button-edge state on map end / script stop. */
    revert_possessed_players();
    restore_timers();
#ifndef SH_SCRIPT_PURE
    memset(spawn_seen, 0, sizeof spawn_seen);
#endif
    memset(g_input_slots, 0, sizeof g_input_slots);
    g_mod_sync_init = 0;
    g_last_sent_mod_mask = 0;
    sh_script_player_3p_reset();
    sh_script_player_kick_reset();
}

static int l_skin(lua_State *L)
{
    void *player = check_player(L, 1, "player:skin");
    lua_pushstring(L, player && g_pe && g_pe->skin_current ? g_pe->skin_current(player) : NULL);
    return 1;
}

static int l_set_skin(lua_State *L)
{
    void *player = check_player(L, 1, "player:set_skin");
    size_t len = 0;
    const char *key = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &len) : NULL;
    lua_pushboolean(L, player && key && len == strlen(key) && g_pe && g_pe->skin_apply &&
                       g_pe->skin_apply(player, key, sh_script_salt(L)));
    return 1;
}

static int l_reset_skin(lua_State *L)
{
    void *player = check_player(L, 1, "player:reset_skin");
    lua_pushboolean(L, player && g_pe && g_pe->skin_apply &&
                       g_pe->skin_apply(player, "default", NULL));
    return 1;
}

static int l_skins(lua_State *L)
{
    const sh_skin_list *list = g_pe && g_pe->skin_available ? g_pe->skin_available() : NULL;
    lua_newtable(L);
    for (size_t i = 0; list && i < list->count; i++) {
        const sh_skin *s = &list->items[i];
        lua_createtable(L, 0, 3);
        lua_pushstring(L, s->key); lua_setfield(L, -2, "id");
        lua_pushstring(L, s->name); lua_setfield(L, -2, "name");
        if (*s->salt) { lua_pushstring(L, s->salt); lua_setfield(L, -2, "mod"); }
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static int l_become_demon(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    const char *def_raw = sh_script_api_check_text(L, 2, "become_demon", "an entityDef name", 255);
    void *player;
    sh_demon_become_opts opts;
    char def_buf[320];
    const char *salt;
    void *demon;

    if (!def_raw[0])
        sh_script_refuse(L, "\"become_demon\" needs a non-empty entityDef name");
    memset(&opts, 0, sizeof opts);
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_istable(L, 3))
            sh_script_refuse(L, "\"become_demon\" needs an options table");
        lua_getfield(L, 3, "health");
        if (!lua_isnil(L, -1)) {
            double v = sh_script_api_check_number(L, -1, "become_demon", "health");
            if (!(v >= 1.0)) sh_script_refuse(L, "\"become_demon\" needs health of 1 or more");
            opts.has_health = 1;
            opts.health = (float)v;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "duration");
        if (!lua_isnil(L, -1)) {
            double v = sh_script_api_check_number(L, -1, "become_demon", "duration");
            if (v < 0.0) sh_script_refuse(L, "\"become_demon\" needs a non-negative duration");
            opts.has_duration = 1;
            opts.duration = (float)v;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "camera_distance");
        if (!lua_isnil(L, -1)) {
            double v = sh_script_api_check_number(L, -1, "become_demon", "camera_distance");
            if (v < 0.0) sh_script_refuse(L, "\"become_demon\" needs a non-negative camera_distance");
            opts.has_camera_distance = 1;
            opts.camera_distance = (float)v;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "fov");
        if (!lua_isnil(L, -1)) {
            double v = sh_script_api_check_number(L, -1, "become_demon", "fov");
            if (v < 30.0 || v > 140.0) sh_script_refuse(L, "\"become_demon\" needs fov between 30 and 140");
            opts.has_fov = 1;
            opts.fov = (float)v;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "spawn_state");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1))
                sh_script_refuse(L, "\"become_demon\" needs spawn_state as a boolean");
            opts.spawn_state = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);
    }

    player = check_player(L, 1, "become_demon");
    if (!player || !g_pe || !g_pe->become_demon) {
        lua_pushnil(L);
        return 1;
    }

    salt = sh_script_salt(L);
    if (!_strnicmp(def_raw, "native:", 7)) {
        _snprintf_s(def_buf, sizeof def_buf, _TRUNCATE, "%s", def_raw + 7);
    } else if (!_strnicmp(def_raw, "mods/", 5)) {
        _snprintf_s(def_buf, sizeof def_buf, _TRUNCATE, "%s", def_raw);
    } else {
        const char *tail = !_strnicmp(def_raw, "entities/", 9) ? def_raw + 9 : def_raw;
        if (salt && salt[0])
            _snprintf_s(def_buf, sizeof def_buf, _TRUNCATE, "mods/%s/%s", salt, tail);
        else
            _snprintf_s(def_buf, sizeof def_buf, _TRUNCATE, "%s", tail);
    }

    if (e && e->decl) {
        const void *d = e->decl("entityDef", def_buf);
        const char *refusal = d ? sh_script_api_spawn_refusal(d) : NULL;
        if (refusal) sh_script_refuse(L, "\"become_demon\" cannot spawn \"%s\": %s", def_buf, refusal);
    }
    sh_script_api_check_room(L, "become_demon");

    demon = g_pe->become_demon(player, def_buf, &opts);
    if (!demon) {
        lua_pushnil(L);
        return 1;
    }
    track_possessed_player(player, 1);
    sh_script_api_push_engine_entity(L, demon);
    return 1;
}

static int l_revert_demon(lua_State *L)
{
    void *player = check_player(L, 1, "revert_demon");
    int ok = 0;
    if (player && g_pe && g_pe->revert_demon) {
        ok = g_pe->revert_demon(player) != 0;
        if (ok) track_possessed_player(player, 0);
    }
    lua_pushboolean(L, ok);
    return 1;
}

static int l_demon_entity(lua_State *L)
{
    void *player = check_player(L, 1, "demon_entity");
    void *demon = (player && g_pe && g_pe->demon_entity) ? g_pe->demon_entity(player) : NULL;
    if (demon) sh_script_api_push_engine_entity(L, demon);
    else lua_pushnil(L);
    return 1;
}

static int l_is_demon_player(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "is_demon_player", NULL);
    lua_pushboolean(L, ent && sh_script_api_kind(ent) == SH_SCRIPT_KIND_DEMON_PLAYER);
    return 1;
}

static int l_demon_owner(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "demon_owner", NULL);
    void *owner = NULL;
    if (ent && sh_script_api_kind(ent) == SH_SCRIPT_KIND_DEMON_PLAYER && g_pe && g_pe->demon_owner)
        owner = g_pe->demon_owner(ent);
    if (owner) sh_script_api_push_engine_entity(L, owner);
    else lua_pushnil(L);
    return 1;
}

static int l_set_demon_camera(lua_State *L)
{
    double dist = sh_script_api_check_number(L, 2, "set_demon_camera", "distance");
    int dur_ms = 0, fov_ms = 0, has_fov = 0;
    float fov = 0.0f;
    void *ent;
    if (dist < 0.0) sh_script_refuse(L, "\"set_demon_camera\" needs a non-negative distance");
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_istable(L, 3))
            sh_script_refuse(L, "\"set_demon_camera\" needs an options table");
        lua_getfield(L, 3, "duration");
        if (!lua_isnil(L, -1)) {
            double d = sh_script_api_check_number(L, -1, "set_demon_camera", "duration");
            if (d < 0.0) sh_script_refuse(L, "\"set_demon_camera\" needs a non-negative duration");
            dur_ms = (int)floor(d * 1000.0 + 0.5);
            fov_ms = dur_ms;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "fov");
        if (!lua_isnil(L, -1)) {
            double f = sh_script_api_check_number(L, -1, "set_demon_camera", "fov");
            if (f < 30.0 || f > 140.0)
                sh_script_refuse(L, "\"set_demon_camera\" needs fov between 30 and 140");
            has_fov = 1;
            fov = (float)f;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "fov_duration");
        if (!lua_isnil(L, -1)) {
            double d = sh_script_api_check_number(L, -1, "set_demon_camera", "fov_duration");
            if (d < 0.0) sh_script_refuse(L, "\"set_demon_camera\" needs a non-negative fov_duration");
            fov_ms = (int)floor(d * 1000.0 + 0.5);
        }
        lua_pop(L, 1);
    }
    ent = sh_script_api_entity(L, 1, "set_demon_camera", NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_DEMON_PLAYER || !g_pe || !g_pe->set_demon_camera) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, g_pe->set_demon_camera(ent, (float)dist, dur_ms, has_fov, fov, fov_ms) != 0);
    return 1;
}

static int l_set_root_motion(lua_State *L)
{
    double power = sh_script_api_check_number(L, 2, "set_root_motion", "power");
    void *ent;
    if (power < 0.0) sh_script_refuse(L, "\"set_root_motion\" needs a non-negative power");
    ent = sh_script_api_entity(L, 1, "set_root_motion", NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_DEMON_PLAYER || !g_pe || !g_pe->set_root_motion) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, g_pe->set_root_motion(ent, (float)power) != 0);
    return 1;
}

static int l_play_torso_anim(lua_State *L)
{
    const char *anim = sh_script_api_check_text(L, 2, "play_torso_anim", "an animation alias", 255);
    int blend_ms = 100, additive = 0;
    void *ent;
    if (!anim[0]) sh_script_refuse(L, "\"play_torso_anim\" needs a non-empty animation alias");
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_istable(L, 3))
            sh_script_refuse(L, "\"play_torso_anim\" needs an options table");
        lua_getfield(L, 3, "blend");
        if (!lua_isnil(L, -1)) {
            double b = sh_script_api_check_number(L, -1, "play_torso_anim", "blend");
            if (b < 0.0) sh_script_refuse(L, "\"play_torso_anim\" needs a non-negative blend");
            blend_ms = (int)floor(b * 1000.0 + 0.5);
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "additive");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1))
                sh_script_refuse(L, "\"play_torso_anim\" needs additive as a boolean");
            additive = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);
    }
    ent = sh_script_api_entity(L, 1, "play_torso_anim", NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_DEMON_PLAYER || !g_pe || !g_pe->play_torso_anim) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, g_pe->play_torso_anim(ent, anim, blend_ms, additive) != 0);
    return 1;
}

#include "script_api_player.gen.h"

void sh_script_player_register(void)
{
    if (g_player_registered) return;
    g_player_registered = 1;
    sh_script_api_add_rows(k_api_player, K_API_PLAYER_COUNT);
    sh_script_api_add_closer(sh_script_player_reset);
    sh_script_api_add_ticker(sh_script_player_sync_client_mods);
#ifndef SH_SCRIPT_PURE
    register_lifecycle();
#endif
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void (*filter_ucmd_fn)(void *player, uint8_t *cmd);
typedef unsigned char (*phys_eval_fn)(void *phys, int dt_ms, int end_ms);
typedef void (*set_lin_vel_fn)(void *phys, const float vel[3], int id);
typedef void (*set_gravity_fn)(void *phys, const float g[3]);
typedef void (*apply_impulse_fn)(void *phys, int id, const float point[3], const float impulse[3]);
typedef uint8_t (*play_3p_anim_fn)(void *player, void *body, const uint16_t *alias, uint8_t loop,
                                   int duration_ms, const void *blend_parms, float rate_scale);
typedef void (*handle_3p_anim_fn)(void *mgr);
typedef void (*apply_3p_deltas_fn)(void *player, void *body, uint32_t flags);
typedef void (*set_3p_delta_flags_fn)(void *body, uint32_t flags);
typedef void (*aligned_align_fn)(void *body, const float origin[3], const float axis[9], int use_align_node);
typedef void (*aligned_stop_anim_fn)(void *body);
typedef uint16_t *(*md6_lookup_alias_fn)(void *md6_def, uint16_t *out_alias, const char *name);
typedef void (*update_kick_fn)(void *player);

static filter_ucmd_fn        g_fn_filter;
static phys_eval_fn          g_fn_eval;
static set_lin_vel_fn        g_fn_set_vel;
static set_gravity_fn        g_fn_set_grav;
static apply_impulse_fn      g_fn_impulse;
static play_3p_anim_fn       g_fn_play_3p;
static handle_3p_anim_fn     g_fn_handle_3p;
static apply_3p_deltas_fn    g_fn_apply_3p_deltas;
static set_3p_delta_flags_fn g_fn_set_3p_flags;
static aligned_align_fn      g_fn_aligned_align;
static aligned_stop_anim_fn  g_fn_aligned_stop;
static md6_lookup_alias_fn   g_fn_md6_lookup;
static update_kick_fn        g_fn_update_kick;

static void *g_tramp_filter;
static void *g_tramp_eval;
static void *g_tramp_handle_3p;
static void *g_tramp_apply_3p_deltas;
static void *g_tramp_update_kick;
static int   g_filter_hooked;
static int   g_eval_hooked;
static int   g_3p_hooked;
static int   g_kick_hooked;
static uint32_t g_phys_off;
static int      g_phys_off_tried;

static uint32_t g_kick_yaw_off;
static uint32_t g_kick_pitch_off;
static uint32_t g_kick_roll_off;
static uint32_t g_kick_fov_off;
static int      g_kick_layout_tried;

static uint32_t g_3p_body_off;
static uint32_t g_3p_cached_anim_off;
static uint32_t g_3p_base_anim_off;
static uint32_t g_3p_flags_off;
static uint32_t g_3p_enabled_off;
static int      g_3p_layout_tried;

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

static void resolve_3p_layout(void)
{
    const sh_rf_host *h;
    sh_rf_field f;
    if (g_3p_layout_tried) return;
    g_3p_layout_tried = 1;
    h = sh_script_reflect_host();
    if (h && sh_rf_find_field(h, "idPlayer", "thirdPersonBody", &f))
        g_3p_body_off = f.offset + 8u;
    else
        g_3p_body_off = SH_PLAYER_3P_BODY_OFF;
    if (h && sh_rf_find_field(h, "idAlignedEntity", "cachedAnimator", &f))
        g_3p_cached_anim_off = f.offset;
    else
        g_3p_cached_anim_off = SH_ALIGNED_CACHED_ANIM_OFF;
    if (h && sh_rf_find_field(h, "idAlignedEntity", "baseAnimInfo", &f))
        g_3p_base_anim_off = f.offset;
    else
        g_3p_base_anim_off = SH_ALIGNED_BASE_ANIM_OFF;
    if (h && sh_rf_find_field(h, "idAlignedEntity", "thirdPersonFlags", &f))
        g_3p_flags_off = f.offset;
    else
        g_3p_flags_off = SH_ALIGNED_3P_FLAGS_OFF;
    if (h && sh_rf_find_field(h, "idAlignedEntity", "enabled", &f))
        g_3p_enabled_off = f.offset;
    else
        g_3p_enabled_off = SH_ALIGNED_ENABLED_OFF;
}

static void resolve_kick_layout(void)
{
    const sh_rf_host *h;
    sh_rf_field comp, f;
    uint32_t base_off = SH_PLAYER_KICK_COMP_OFF;
    if (g_kick_layout_tried) return;
    g_kick_layout_tried = 1;
    h = sh_script_reflect_host();
    if (h && sh_rf_find_field(h, "idPlayer", "weaponKickComponent", &comp))
        base_off = comp.offset;
    g_kick_yaw_off   = base_off + ((h && sh_rf_find_field(h, "idWeaponKickComponent", "yawOffset", &f))   ? f.offset : SH_KICK_YAW_REL);
    g_kick_pitch_off = base_off + ((h && sh_rf_find_field(h, "idWeaponKickComponent", "pitchOffset", &f)) ? f.offset : SH_KICK_PITCH_REL);
    g_kick_roll_off  = base_off + ((h && sh_rf_find_field(h, "idWeaponKickComponent", "rollOffset", &f))  ? f.offset : SH_KICK_ROLL_REL);
    g_kick_fov_off   = base_off + ((h && sh_rf_find_field(h, "idWeaponKickComponent", "fovOffset", &f))   ? f.offset : SH_KICK_FOV_REL);
}

static void detour_update_weapon_kick(void *player)
{
    update_kick_fn orig = (update_kick_fn)g_tramp_update_kick;
    if (orig) orig(player);
    if (!g_kick_active_count || !kick_owner(player)) return;
    {
        player_kick_slot *s = find_kick_slot(player, 0);
        if (!s || !s->active) return;
        resolve_kick_layout();
        __try {
            uint8_t *p = (uint8_t *)player;
            *(float *)(p + g_kick_yaw_off)   += s->yaw;
            *(float *)(p + g_kick_pitch_off) += s->pitch;
            *(float *)(p + g_kick_roll_off)  += s->roll;
            *(float *)(p + g_kick_fov_off)   += s->fov;
        } __except (av_only(GetExceptionCode())) { }
    }
}

static int want_kick_hook(void)
{
    if (g_kick_hooked) return 1;
    if (!g_fn_update_kick) return 0;
    g_tramp_update_kick = hook_prepare((void *)g_fn_update_kick, (void *)detour_update_weapon_kick,
                                       SH_PLAYER_UPDATE_KICK_STOLEN);
    if (g_tramp_update_kick && hook_commit(g_tramp_update_kick) == B2_PATCH_OK) {
        g_kick_hooked = 1;
        backend_log("SCRIPTS: player view-kick hook (idPlayer::UpdateWeaponKick) installed");
        return 1;
    }
    if (g_tramp_update_kick) {
        hook_unpatch(g_tramp_update_kick);
        g_tramp_update_kick = NULL;
    }
    return 0;
}

static int pe_set_view_kick(void *player, int active, float pitch, float yaw, float roll, float fov)
{
    (void)pitch; (void)yaw; (void)roll; (void)fov;
    if (!player) return 0;
    if (active && !want_kick_hook()) return 0;
    return 1;
}

static int pe_get_view_kick(void *player, float out[4])
{
    if (!player || !out) return 0;
    resolve_kick_layout();
    __try {
        const uint8_t *p = (const uint8_t *)player;
        out[0] = *(const float *)(p + g_kick_pitch_off);
        out[1] = *(const float *)(p + g_kick_yaw_off);
        out[2] = *(const float *)(p + g_kick_roll_off);
        out[3] = *(const float *)(p + g_kick_fov_off);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static void pe_reset_view_kick(void)
{
    /* Next UpdateWeaponKick tick overwrites offsets cleanly because g_kick_active_count == 0. */
}

static void *body_of(void *player)
{
    void *body = NULL;
    resolve_3p_layout();
    if (!player || !g_3p_body_off) return NULL;
    __try { body = *(void *const *)((const uint8_t *)player + g_3p_body_off); }
    __except (av_only(GetExceptionCode())) { body = NULL; }
    return body;
}

static uint8_t *phys_of(void *player)
{
    uint32_t off;
    if (!player) return NULL;
    if (sh_script_api_kind(player) == SH_SCRIPT_KIND_DEMON_PLAYER)
        return (uint8_t *)player + 0xBA90u;
    off = player_phys_offset();
    return off ? ((uint8_t *)player + off) : NULL;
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

static int pe_add_impulse(void *player, const float impulse[3], int body, const float *point)
{
    uint8_t *phys = phys_of(player);
    float origin[3] = { 0, 0, 0 };
    if (!phys || !g_fn_impulse) return 0;
    __try {
        memcpy(origin, phys + SH_PHYS_ORIGIN_OFF, sizeof origin);
        g_fn_impulse(phys, body, point ? point : origin, impulse);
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

/* The bit the noClip command toggles; the player's next movement update turns it into the movement type. */
static int pe_set_noclip(void *player, int on)
{
    uint8_t *flags = (uint8_t *)player + SH_PLAYER_NOCLIP_OFF;
    if (!player) return 0;
    __try {
        if (on) *flags |= SH_PLAYER_NOCLIP_BIT;
        else *flags &= (uint8_t)~SH_PLAYER_NOCLIP_BIT;
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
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

/* Writes the physics object's copy only: enough to put back what a call changed within one movement update. */
static int pe_set_view_angles(void *player, const float ang[3])
{
    uint8_t *phys = phys_of(player);
    if (!phys) return 0;
    __try { memcpy(phys + SH_PHYS_VIEW_ANGLES_OFF, ang, sizeof(float) * 3); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

/* ---- Native 3P clip playback, root motion, and decoupled body yaw ---- */

static void want_3p_hooks(void);

static player_3p_slot *find_3p_slot_by_ptr(void *player)
{
    int i;
    if (!player) return NULL;
    for (i = 0; i < SH_PLAYER_3P_MAX_SLOTS; i++) {
        if (g_3p_slots[i].in_use && g_3p_slots[i].last_player == player)
            return &g_3p_slots[i];
    }
    return NULL;
}

static void init_blend_parms(uint8_t bp[40], float blend_sec)
{
    int frames = sh_script_player_blend_frames((double)blend_sec);
    uint64_t *q = (uint64_t *)bp;
    q[0] = 0;
    q[1] = 0;
    q[2] = 0;
    q[3] = 0x7FFF0000ULL;
    q[4] = 0;
    *(int16_t *)(bp + 0x1Eu) = (int16_t)frames;
}

static void save_body_state(player_3p_slot *slot, void *body)
{
    if (!slot || !body || slot->has_saved_body) return;
    resolve_3p_layout();
    __try {
        slot->saved_flags    = *(const uint32_t *)((const uint8_t *)body + g_3p_flags_off);
        slot->saved_enabled  = *(const uint8_t *)((const uint8_t *)body + g_3p_enabled_off);
        slot->has_saved_body = 1;
    } __except (av_only(GetExceptionCode())) { /* ignore */ }
}

static void apply_decoupled_yaw_to_bodies(void *player, void *body, float yaw_deg, int keep_root_origin)
{
    float axis[9], quat[4], origin[3];
    uint8_t *phys = phys_of(player);
    sh_script_player_yaw_axis(yaw_deg, axis);
    sh_script_player_yaw_quat(yaw_deg, quat);

    /* Co-op peer MP body orientation quaternions (idPlayer +0x45A60 / +0x45A70). */
    if (player) {
        __try {
            memcpy((uint8_t *)player + SH_PLAYER_MP_PREV_QUAT_OFF, quat, sizeof quat);
            memcpy((uint8_t *)player + SH_PLAYER_MP_CUR_QUAT_OFF,  quat, sizeof quat);
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }

    /* Local 3P aligned body (idAlignedEntity): keep origin on player when root motion is not driving it. */
    if (body && g_fn_aligned_align && !keep_root_origin && phys) {
        __try {
            memcpy(origin, phys + SH_PHYS_ORIGIN_OFF, sizeof origin);
            g_fn_aligned_align(body, origin, axis, 0);
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }
}

static int pe_play_3p_anim(void *player, const sh_player_3p_anim_opts *opts)
{
    void *body;
    uint8_t *phys;
    uint16_t alias = 0xFFFFu;
    uint8_t bp[40];
    uint8_t started = 0;
    float yaw_deg = 0.0f;
    float origin[3] = { 0, 0, 0 };
    float axis[9];
    player_3p_slot *slot;

    if (!player || !opts || !g_fn_play_3p) return 0;
    want_3p_hooks();
    resolve_3p_layout();
    body = body_of(player);
    if (!body) return 0;

    slot = find_3p_slot(player, 1);
    save_body_state(slot, body);

    if (opts->has_yaw) {
        yaw_deg = opts->yaw_deg;
    } else {
        float ang[3] = { 0, 0, 0 };
        if (pe_get_view_angles(player, ang)) yaw_deg = ang[1];
    }

    __try {
        *(uint8_t *)((uint8_t *)body + g_3p_enabled_off) = 1;
        if (opts->has_alias_id) {
            alias = opts->alias_id;
        } else if (g_fn_md6_lookup && opts->anim && opts->anim[0]) {
            void *cached = *(void *const *)((const uint8_t *)body + g_3p_cached_anim_off);
            void *md6_def = cached ? *(void *const *)((const uint8_t *)cached + SH_ALIGNED_MODEL_DEF_OFF) : NULL;
            if (md6_def) g_fn_md6_lookup(md6_def, &alias, opts->anim);
        }
        if (alias == 0xFFFFu) return 0;

        phys = phys_of(player);
        if (phys && g_fn_aligned_align) {
            memcpy(origin, phys + SH_PHYS_ORIGIN_OFF, sizeof origin);
            sh_script_player_yaw_axis(yaw_deg, axis);
            g_fn_aligned_align(body, origin, axis, 0);
        }

        init_blend_parms(bp, opts->blend_in);
        started = g_fn_play_3p(player, body, &alias, opts->loop ? 1 : 0,
                               opts->duration_ms, bp, opts->rate);
        if (started) {
            uint32_t *flags_ptr = (uint32_t *)((uint8_t *)body + g_3p_flags_off);
            if (opts->root_motion) {
                uint32_t delta_flags = SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE | opts->flags;
                *flags_ptr &= ~SH_3P_FLAG_ALIGN_TO_PLAYER;
                if (g_fn_set_3p_flags) g_fn_set_3p_flags(body, delta_flags);
                else *flags_ptr |= delta_flags;
            } else if (opts->has_yaw) {
                *flags_ptr = (*flags_ptr & ~(SH_3P_FLAG_ALIGN_TO_PLAYER | SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE))
                             | opts->flags;
            } else if (opts->flags) {
                *flags_ptr |= opts->flags;
            }
            if (opts->has_yaw) {
                apply_decoupled_yaw_to_bodies(player, body, yaw_deg, opts->root_motion);
            }
        }
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    return started != 0;
}

static int pe_stop_3p_anim(void *player, float blend_out_sec)
{
    void *body;
    player_3p_slot *slot;
    (void)blend_out_sec;
    if (!player) return 0;
    resolve_3p_layout();
    body = body_of(player);
    slot = find_3p_slot(player, 0);
    if (!body) return 0;
    __try {
        if (g_fn_aligned_stop) g_fn_aligned_stop(body);
        if (slot && slot->has_saved_body) {
            uint32_t restore_flags = slot->saved_flags & ~(SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE);
            if (slot->explicit_yaw) restore_flags &= ~SH_3P_FLAG_ALIGN_TO_PLAYER;
            *(uint32_t *)((uint8_t *)body + g_3p_flags_off) = restore_flags;
            *(uint8_t *)((uint8_t *)body + g_3p_enabled_off) = slot->saved_enabled;
            if (!slot->explicit_yaw) slot->has_saved_body = 0;
        } else {
            uint32_t *flags_ptr = (uint32_t *)((uint8_t *)body + g_3p_flags_off);
            *flags_ptr &= ~(SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE);
        }
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static int pe_get_3p_anim_state(void *player, sh_player_3p_anim_state *out)
{
    void *body;
    int now_ms = 0;
    if (!player || !out) return 0;
    resolve_3p_layout();
    body = body_of(player);
    if (!body) return 0;
    __try {
        const uint8_t *base_info = (const uint8_t *)body + g_3p_base_anim_off;
        int16_t cur_alias = *(const int16_t *)(base_info);
        int32_t dur_ms    = *(const int32_t *)(base_info + SH_ALIGNED_BASE_DURATION_REL);
        int32_t start_ms  = *(const int32_t *)(base_info + SH_ALIGNED_BASE_START_TIME_REL);
        uint32_t flags    = *(const uint32_t *)((const uint8_t *)body + g_3p_flags_off);
        if (cur_alias != -1) {
            out->playing = 1;
            if (sh_script_api_now_ms(&now_ms) && start_ms > 0) {
                int dt = now_ms - start_ms;
                out->elapsed = dt > 0 ? (double)dt * 0.001 : 0.0;
            }
            if (dur_ms > 0) out->duration = (double)dur_ms * 0.001;
            if ((flags & SH_3P_FLAG_APPLY_DELTAS) != 0) out->root_motion = 1;
        } else if (out->playing) {
            /* Engine animator cleared curAliasHandle; mark finished. */
            out->playing = 0;
            out->root_motion = 0;
        }
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

static int pe_set_body_yaw(void *player, float yaw_deg)
{
    void *body;
    player_3p_slot *slot;
    if (!player) return 0;
    want_3p_hooks();
    resolve_3p_layout();
    body = body_of(player);
    slot = find_3p_slot(player, 1);
    if (body) {
        save_body_state(slot, body);
        __try {
            *(uint32_t *)((uint8_t *)body + g_3p_flags_off) &= ~SH_3P_FLAG_ALIGN_TO_PLAYER;
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }
    apply_decoupled_yaw_to_bodies(player, body, yaw_deg, (slot && slot->playing && slot->root_motion));
    return 1;
}

static int pe_clear_body_yaw(void *player)
{
    void *body;
    player_3p_slot *slot;
    if (!player) return 0;
    resolve_3p_layout();
    body = body_of(player);
    slot = find_3p_slot(player, 0);
    if (body) {
        __try {
            uint32_t *flags_ptr = (uint32_t *)((uint8_t *)body + g_3p_flags_off);
            if (slot && slot->has_saved_body && !slot->playing) {
                *flags_ptr = slot->saved_flags;
                *(uint8_t *)((uint8_t *)body + g_3p_enabled_off) = slot->saved_enabled;
                slot->has_saved_body = 0;
            } else if (!(slot && slot->playing && slot->root_motion)) {
                *flags_ptr |= SH_3P_FLAG_ALIGN_TO_PLAYER;
            }
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }
    return 1;
}

static void pe_reset_3p(void)
{
    /* Active slots were already stopped/cleared by sh_script_player_3p_reset();
     * detours now see g_3p_active_count == 0 and pass straight through. */
}

/* ---- HandleThirdPersonAnim & ApplyThirdPersonAnimDeltas detours ---- */

static void detour_handle_3p_anim(void *mgr)
{
    handle_3p_anim_fn orig = (handle_3p_anim_fn)g_tramp_handle_3p;
    void *player = NULL;
    void *body = NULL;
    player_3p_slot *slot;

    if (!mgr || !g_3p_active_count) {
        orig(mgr);
        return;
    }

    __try { player = *(void *const *)((const uint8_t *)mgr + 0x28u); }
    __except (av_only(GetExceptionCode())) { player = NULL; }

    slot = find_3p_slot_by_ptr(player);
    if (!slot || (!slot->playing && !slot->has_yaw)) {
        orig(mgr);
        return;
    }

    body = body_of(player);
    if (body) {
        __try {
            uint32_t *flags_ptr = (uint32_t *)((uint8_t *)body + g_3p_flags_off);
            if (slot->has_yaw || (slot->playing && slot->root_motion)) {
                *flags_ptr &= ~SH_3P_FLAG_ALIGN_TO_PLAYER;
            }
            if (slot->playing && slot->root_motion) {
                *flags_ptr |= (SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE | slot->extra_flags);
            }
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }

    orig(mgr);

    if (slot->has_yaw) {
        apply_decoupled_yaw_to_bodies(player, body, slot->yaw_deg, slot->playing && slot->root_motion);
    }

    if (slot->playing && body) {
        __try {
            int16_t cur_alias = *(const int16_t *)((const uint8_t *)body + g_3p_base_anim_off);
            if (cur_alias == -1) {
                slot->playing     = 0;
                slot->root_motion = 0;
                slot->anim[0]     = '\0';
                slot->extra_flags = 0;
                if (!slot->explicit_yaw) {
                    slot->has_yaw = 0;
                    slot->yaw_deg = 0.0f;
                }
                if (slot->has_saved_body) {
                    uint32_t restore_flags = slot->saved_flags & ~(SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE);
                    if (slot->explicit_yaw) restore_flags &= ~SH_3P_FLAG_ALIGN_TO_PLAYER;
                    *(uint32_t *)((uint8_t *)body + g_3p_flags_off) = restore_flags;
                    *(uint8_t *)((uint8_t *)body + g_3p_enabled_off) = slot->saved_enabled;
                    if (!slot->explicit_yaw) slot->has_saved_body = 0;
                }
                if (!slot->has_yaw) slot->in_use = 0;
                recompute_3p_active();
            }
        } __except (av_only(GetExceptionCode())) { /* ignore */ }
    }
}

static void detour_apply_3p_deltas(void *player, void *body, uint32_t flags)
{
    apply_3p_deltas_fn orig = (apply_3p_deltas_fn)g_tramp_apply_3p_deltas;
    player_3p_slot *slot;
    float saved_ang[3] = { 0, 0, 0 };
    int keep_view = 0;

    if (!player || !body || !g_3p_active_count) {
        orig(player, body, flags);
        return;
    }

    slot = find_3p_slot_by_ptr(player);
    if (slot && slot->playing && slot->root_motion) {
        /* Guarantee player physics sweep + wall/floor/step collision clip trace. */
        flags |= (SH_3P_FLAG_APPLY_DELTAS | SH_3P_FLAG_CLIP_TRACE | slot->extra_flags);
        /* When body yaw is decoupled (e.g. Dark Souls omni-roll), preserve the player's
         * free camera view angles across ApplyThirdPersonAnimDeltas so clip root rotation
         * never yanks the third-person camera. */
        if (slot->has_yaw && pe_get_view_angles(player, saved_ang)) {
            keep_view = 1;
        }
    }

    orig(player, body, flags);

    if (keep_view) {
        pe_set_view_angles(player, saved_ang);
    }
}

static void want_3p_hooks(void)
{
    if (g_3p_hooked) return;
    g_3p_hooked = 1;
    if (g_fn_handle_3p) {
        g_tramp_handle_3p = hook_prepare((void *)g_fn_handle_3p, (void *)detour_handle_3p_anim,
                                         SH_PLAYER_HANDLE_3P_STOLEN);
        if (g_tramp_handle_3p && hook_commit(g_tramp_handle_3p) == B2_PATCH_OK) {
            backend_log("SCRIPTS: player 3P hook (HandleThirdPersonAnim) installed");
        } else if (g_tramp_handle_3p) {
            hook_unpatch(g_tramp_handle_3p);
            g_tramp_handle_3p = NULL;
        }
    }
    if (g_fn_apply_3p_deltas) {
        g_tramp_apply_3p_deltas = hook_prepare_rip_load((void *)g_fn_apply_3p_deltas,
                                                        (void *)detour_apply_3p_deltas,
                                                        SH_PLAYER_APPLY_3P_DELTAS_STOLEN,
                                                        SH_PLAYER_APPLY_3P_DELTAS_RIP_LOAD);
        if (g_tramp_apply_3p_deltas && hook_commit(g_tramp_apply_3p_deltas) == B2_PATCH_OK) {
            backend_log("SCRIPTS: player 3P root-motion hook (ApplyThirdPersonAnimDeltas) installed");
        } else if (g_tramp_apply_3p_deltas) {
            hook_unpatch(g_tramp_apply_3p_deltas);
            g_tramp_apply_3p_deltas = NULL;
        }
    }
}

/* ---- FilterUserCmd detour -> on.before_player_input(player, cmd) ---- */

static void (*g_attack_observer)(void *, int);
static void (*g_move_command_observer)(void *, int);

static int clamp_i8(int v) { return v < -127 ? -127 : (v > 127 ? 127 : v); }

static void *pe_demon_entity(void *player);
static void *g_demon_vt_raw[478];
static int   g_demon_type_ready;

static void detour_filter_ucmd(void *player, uint8_t *cmd)
{
    ((filter_ucmd_fn)g_tramp_filter)(player, cmd);
    if (!cmd || !sh_script_hooks_on_game_thread()) return;
    if (g_attack_observer) {
        __try {
            g_attack_observer(player, !cmd[SH_UCMD_INHIBITED_OFF] && (cmd[SH_UCMD_BUTTONS_OFF] & 1));
        } __except (EXCEPTION_EXECUTE_HANDLER) { }
    }
    if (g_move_command_observer) g_move_command_observer(player, !cmd[SH_UCMD_INHIBITED_OFF] &&
                         (cmd[SH_UCMD_FORWARD_OFF] || cmd[SH_UCMD_RIGHT_OFF]));
    if (!sh_script_on_owner_thread()) return;
    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        void *lp = sh_entity_local_player();
        if (!lp || player != lp) return;
        sh_script_player_sync_client_mods();
    }
    if (g_demon_type_ready) {
        void *dm = pe_demon_entity(player);
        if (dm) {
            const void *vt = NULL;
            __try { vt = *(const void *const *)dm; } __except (av_only(GetExceptionCode())) { vt = NULL; }
            if (vt == (const void *)&g_demon_vt_raw[1]) return;
        }
    }
    if (!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_PLAYER_INPUT)) return;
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
    if (phys && sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_MOVE) && sh_script_on_owner_thread()) {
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

void sh_script_player_observe_attack(void (*observer)(void *, int))
{
    want_input_hook();
    if (g_filter_hooked) g_attack_observer = observer;
}

int sh_script_player_observe_move_command(void (*observer)(void *, int))
{
    want_input_hook();
    if (g_filter_hooked) g_move_command_observer = observer;
    return g_filter_hooked;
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

static int pe_key_down(int vk)
{
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (pid != GetCurrentProcessId()) return 0;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

/* Slot 374 starts timed protection. A zero end time disables expiry, while
 * calling the slot with zero would leave protection on until the next tick. */
#define PLAYER_INVULN_END  0x46e68u
#define PLAYER_INVULN_FLAG 0x46e6cu

static int pe_invulnerability(void *player, int *enabled, int *end_ms)
{
    __try {
        *enabled = *((uint8_t *)player + PLAYER_INVULN_FLAG) != 0;
        memcpy(end_ms, (uint8_t *)player + PLAYER_INVULN_END, sizeof *end_ms);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int pe_set_invulnerability(void *player, float seconds, int enabled, int end_ms)
{
    typedef void (*start_fn)(void *, float);
    __try {
        if (seconds > 0) ((start_fn)(*(void ***)player)[374])(player, seconds);
        else {
            memcpy((uint8_t *)player + PLAYER_INVULN_END, &end_ms, sizeof end_ms);
            *((uint8_t *)player + PLAYER_INVULN_FLAG) = enabled != 0;
        }
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

/* ---- Concrete base idDemonPlayer runtime (build 13954591, VK + GL) ---- */

#define SH_DEMON_PLAYER_SIZE        0x2E7F0u
#define SH_DEMON_FSM_OFF            0xB278u
#define SH_DEMON_FSM_STATES_OFF     0xB288u
#define SH_DEMON_CAM_FOV_OFF        0x17FB4u
#define SH_DEMON_CAM_DIST_OFF       0x17FC0u
#define SH_DEMON_CAM_DIST_END_OFF   0x17FFCu
#define SH_DEMON_CAM_FOV_END_OFF    0x18038u
#define SH_DEMON_OWNER_MPTR_OFF     0x19718u
#define SH_DEMON_OWNER_PTR_OFF      0x19720u
#define SH_PLAYER_GET_DEMON_VSLOT   111u

typedef void   *(*demon_ctor_fn)(void *self);
typedef void    (*demon_update_speed_fn)(void *self);
typedef void    (*demon_set_and_hide_fn)(void *demon, void *player);
typedef void    (*demon_return_fn)(void *demon);
typedef uint64_t(*demon_fsm_set_state_fn)(void *fsm, int state);
typedef uint8_t (*demon_torso_blend_fn)(void *demon, const uint16_t *alias_ptr, int blend_ms, uint8_t additive);
typedef void   *(*engine_op_new_fn)(size_t sz);
typedef void    (*demon_init_fsm_fn)(void *demon);
typedef void    (*demon_process_input_fn)(void *demon, const uint8_t *prev_cmd, uint8_t *cur_cmd);

static demon_ctor_fn          g_fn_demon_ctor;
static demon_update_speed_fn  g_fn_demon_update_speed;
static demon_set_and_hide_fn  g_fn_demon_set_and_hide;
static demon_return_fn        g_fn_demon_return_to_player;
static demon_fsm_set_state_fn g_fn_demon_fsm_set_state;
static demon_torso_blend_fn   g_fn_demon_torso_blend;
static engine_op_new_fn       g_fn_engine_new;
static demon_init_fsm_fn      g_fn_rev_init_fsm;
static demon_process_input_fn g_fn_demon_base_process_input;

static void *pe_demon_owner(void *demon);

static void custom_demon_init_fsm(void *demon)
{
    if (!demon || !g_fn_rev_init_fsm) return;
    g_fn_rev_init_fsm(demon);
    /* Destroy Revenant-specific attack state 6, keeping only the 8 universal base idDemonPlayer states. */
    __try {
        void **slot6 = (void **)((uint8_t *)demon + SH_DEMON_FSM_STATES_OFF + 6u * sizeof(void *));
        void *st6 = *slot6;
        if (st6) {
            typedef void (*dtor_fn)(void *, uint64_t);
            dtor_fn dtor = (*(dtor_fn **)st6)[0];
            if (dtor) dtor(st6, 1u);
            *slot6 = NULL;
        }
    } __except (av_only(GetExceptionCode())) { }
}

static void custom_demon_process_input(void *demon, const uint8_t *prev_cmd, uint8_t *cur_cmd)
{
    if (demon && cur_cmd && sh_script_hooks_on_game_thread() && sh_script_on_owner_thread()) {
        void *owner = pe_demon_owner(demon);
        if (owner) {
            if (sh_script_realm() == SH_API_REALM_CLIENT) {
                void *lp = sh_entity_local_player();
                if (lp && owner == lp) sh_script_player_sync_client_mods();
            }
            if (sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_PLAYER_INPUT)) {
                sh_script_handle ply_h = handle_for_player(owner);
                if (ply_h) {
                    int forward = 0, right = 0, up = 0, inhibited = 0;
                    uint32_t buttons = 0;
                    int ok_read = 0;
                    __try {
                        forward   = (int)(int8_t)cur_cmd[SH_UCMD_FORWARD_OFF];
                        right     = (int)(int8_t)cur_cmd[SH_UCMD_RIGHT_OFF];
                        up        = (int)(int8_t)cur_cmd[SH_UCMD_UP_OFF];
                        buttons   = *(const uint32_t *)(cur_cmd + SH_UCMD_BUTTONS_OFF);
                        inhibited = cur_cmd[SH_UCMD_INHIBITED_OFF] != 0;
                        ok_read   = 1;
                    } __except (av_only(GetExceptionCode())) { ok_read = 0; }
                    if (ok_read) {
                        sh_script_player_dispatch_ucmd(ply_h, &forward, &right, &up, &buttons, &inhibited);
                        __try {
                            cur_cmd[SH_UCMD_FORWARD_OFF]   = (uint8_t)(int8_t)clamp_i8(forward);
                            cur_cmd[SH_UCMD_RIGHT_OFF]     = (uint8_t)(int8_t)clamp_i8(right);
                            cur_cmd[SH_UCMD_UP_OFF]        = (uint8_t)(int8_t)clamp_i8(up);
                            *(uint32_t *)(cur_cmd + SH_UCMD_BUTTONS_OFF) = buttons;
                            cur_cmd[SH_UCMD_INHIBITED_OFF] = (uint8_t)(inhibited ? 1 : 0);
                        } __except (av_only(GetExceptionCode())) { }
                    }
                }
            }
        }
    }
    if (g_fn_demon_base_process_input && pe_demon_owner(demon) != NULL)
        g_fn_demon_base_process_input(demon, prev_cmd, cur_cmd);
}

static void *custom_demon_create_instance(void)
{
    void *obj;
    if (!g_fn_engine_new || !g_fn_demon_ctor || !g_demon_type_ready) return NULL;
    obj = g_fn_engine_new(SH_DEMON_PLAYER_SIZE);
    if (!obj) return NULL;
    g_fn_demon_ctor(obj);
    *(void ***)obj = &g_demon_vt_raw[1];
    return obj;
}

static void *custom_demon_placement_create(void *buf, size_t req_size)
{
    if (!buf || req_size > SH_DEMON_PLAYER_SIZE || !g_fn_demon_ctor || !g_demon_type_ready) return NULL;
    g_fn_demon_ctor(buf);
    *(void ***)buf = &g_demon_vt_raw[1];
    return buf;
}

static void install_concrete_demon_player(const uint8_t *module_base)
{
    const void *const *vt_base;
    const void *const *vt_rev;
    typedef void *(*get_type_fn)(void);
    uint8_t *ti = NULL;
    const char *tname = NULL;
    int32_t tsize = 0;
    DWORD old_prot = 0;

    if (g_demon_type_ready) return;
    if (!g_fn_demon_ctor || !g_fn_demon_update_speed || !g_fn_engine_new) return;
    if (!sh_rtti_classes()) sh_rtti_build(module_base, (uintptr_t)module_base);
    vt_base = sh_rtti_vtable("idDemonPlayer");
    vt_rev  = sh_rtti_vtable("idDemonPlayer_Revenant");
    if (!vt_base || !vt_rev || sh_rtti_slots(vt_base) < 477u || sh_rtti_slots(vt_rev) < 477u) {
        backend_log("SCRIPTS: idDemonPlayer RTTI vtable check failed; custom base idDemonPlayer disabled");
        return;
    }
    __try {
        g_fn_rev_init_fsm = (demon_init_fsm_fn)vt_rev[443];
        g_fn_demon_base_process_input = (demon_process_input_fn)vt_base[440];
        g_demon_vt_raw[0] = (void *)vt_base[-1];
        memcpy(&g_demon_vt_raw[1], vt_base, 477u * sizeof(void *));
        g_demon_vt_raw[1 + 440] = (void *)custom_demon_process_input;
        g_demon_vt_raw[1 + 443] = (void *)custom_demon_init_fsm;
        g_demon_vt_raw[1 + 465] = (void *)g_fn_demon_update_speed;

        ti = (uint8_t *)((get_type_fn)vt_base[0])();
        if (ti) {
            tname = *(const char *const *)ti;
            tsize = *(const int32_t *)(ti + 0x64u);
        }
    } __except (av_only(GetExceptionCode())) {
        ti = NULL;
    }
    if (!ti || !tname || strcmp(tname, "idDemonPlayer") != 0 || tsize != (int32_t)SH_DEMON_PLAYER_SIZE) {
        backend_log("SCRIPTS: idDemonPlayer::Type layout mismatch; custom base idDemonPlayer disabled");
        return;
    }
    sh_script_api_register_demon_vtable(&g_demon_vt_raw[1]);
    g_demon_type_ready = 1;
    if (VirtualProtect(ti + 0x28u, 0x40u, PAGE_READWRITE, &old_prot)) {
        *(void **)(ti + 0x28u)  = (void *)custom_demon_create_instance;
        *(void **)(ti + 0x30u)  = (void *)custom_demon_create_instance;
        *(void **)(ti + 0x38u)  = (void *)custom_demon_placement_create;
        *(uint8_t *)(ti + 0x60u) = 0u;
        VirtualProtect(ti + 0x28u, 0x40u, old_prot, &old_prot);
        backend_log("SCRIPTS: concrete base idDemonPlayer::Type activated (sizeof=0x2E7F0)");
    } else {
        g_demon_type_ready = 0;
        sh_script_api_register_demon_vtable(NULL);
    }
}

static void *pe_demon_entity(void *player)
{
    typedef void *(*get_demon_fn)(void *);
    void *dm = NULL;
    if (!player || sh_script_api_kind(player) != SH_SCRIPT_KIND_PLAYER) return NULL;
    __try {
        get_demon_fn fn = ((get_demon_fn *const *)player)[0][SH_PLAYER_GET_DEMON_VSLOT];
        if (fn) dm = fn(player);
    } __except (av_only(GetExceptionCode())) { dm = NULL; }
    if (dm && sh_script_api_kind(dm) == SH_SCRIPT_KIND_DEMON_PLAYER) return dm;
    return NULL;
}

static void *pe_demon_owner(void *demon)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ply = NULL;
    uint32_t sid = SH_SCRIPT_SPAWN_ID_NONE;
    if (!demon || sh_script_api_kind(demon) != SH_SCRIPT_KIND_DEMON_PLAYER) return NULL;
    __try {
        sid = *(const uint32_t *)((const uint8_t *)demon + SH_DEMON_OWNER_MPTR_OFF);
        ply = *(void *const *)((const uint8_t *)demon + SH_DEMON_OWNER_PTR_OFF);
    } __except (av_only(GetExceptionCode())) { sid = SH_SCRIPT_SPAWN_ID_NONE; ply = NULL; }
    if (e && e->resolve && sid != SH_SCRIPT_SPAWN_ID_NONE) {
        void *resolved = e->resolve(sid);
        if (resolved) ply = resolved;
    }
    return (ply && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER) ? ply : NULL;
}

static int pe_set_demon_camera(void *demon, float distance, int duration_ms, int has_fov, float fov, int fov_ms)
{
    sh_script_earg args[5];
    int ok;
    if (!demon || sh_script_api_kind(demon) != SH_SCRIPT_KIND_DEMON_PLAYER) return 0;
    args[0] = sh_script_earg_no_anim();
    args[1] = sh_script_earg_float(distance);
    args[2] = sh_script_earg_int(duration_ms > 0 ? duration_ms : 0);
    args[3] = sh_script_earg_int(0);
    args[4] = sh_script_earg_int(0);
    ok = sh_script_api_event(demon, "ae_slideCameraToDistance", args, 5, NULL);
    if (duration_ms <= 0) {
        __try {
            *(float *)((uint8_t *)demon + SH_DEMON_CAM_DIST_OFF)     = distance;
            *(float *)((uint8_t *)demon + SH_DEMON_CAM_DIST_END_OFF) = distance;
            ok = 1;
        } __except (av_only(GetExceptionCode())) { }
    }
    if (has_fov) {
        (void)fov_ms;
        __try {
            *(float *)((uint8_t *)demon + SH_DEMON_CAM_FOV_OFF)     = fov;
            *(float *)((uint8_t *)demon + SH_DEMON_CAM_FOV_END_OFF) = fov;
        } __except (av_only(GetExceptionCode())) { }
    }
    return ok;
}

static int pe_set_root_motion(void *demon, float power)
{
    sh_script_earg args[3];
    if (!demon || sh_script_api_kind(demon) != SH_SCRIPT_KIND_DEMON_PLAYER) return 0;
    args[0] = sh_script_earg_no_anim();
    args[1] = sh_script_earg_float(power);
    args[2] = sh_script_earg_int(1);
    return sh_script_api_event(demon, "ae_setAnimMotionPower", args, 3, NULL);
}

static int pe_play_torso_anim(void *demon, const char *anim, int blend_ms, int additive)
{
    uint16_t alias = 0xFFFFu;
    uint8_t started = 0;
    if (!demon || !anim || !anim[0] || !g_fn_demon_torso_blend || !g_fn_md6_lookup) return 0;
    if (sh_script_api_kind(demon) != SH_SCRIPT_KIND_DEMON_PLAYER) return 0;
    resolve_3p_layout();
    __try {
        void *animator = *(void *const *)((const uint8_t *)demon + g_3p_cached_anim_off);
        void *md6_def  = animator ? *(void *const *)((const uint8_t *)animator + SH_ALIGNED_MODEL_DEF_OFF) : NULL;
        if (md6_def) {
            g_fn_md6_lookup(md6_def, &alias, anim);
            if (alias == 0xFFFFu) {
                const char *mname = *(const char *const *)((const uint8_t *)md6_def + 0x08u);
                if (mname && !_strnicmp(mname, "mods/", 5)) {
                    const char *sl = strchr(mname + 5, '/');
                    if (sl && sl > mname + 5 && (size_t)(sl - (mname + 5)) < 32u) {
                        char salt_buf[32], cand[384];
                        const char *tail = !_strnicmp(anim, "animations/", 11) ? anim + 11 : anim;
                        size_t sn = (size_t)(sl - (mname + 5));
                        memcpy(salt_buf, mname + 5, sn);
                        salt_buf[sn] = '\0';
                        _snprintf_s(cand, sizeof cand, _TRUNCATE, "md6/mods/%s/%s", salt_buf, tail);
                        g_fn_md6_lookup(md6_def, &alias, cand);
                    }
                }
            }
        }
        if (alias != 0xFFFFu)
            started = g_fn_demon_torso_blend(demon, &alias, blend_ms, (uint8_t)(additive != 0));
    } __except (av_only(GetExceptionCode())) { started = 0; }
    return started != 0;
}

#define SH_DEMON_RESTORE_PLAYER_ALIVE_OFF 0xECF4u
#define SH_DEMON_DEATH_ANIM_STARTED_OFF   0x29B81u
#define SH_PLAYER_POSSESSION_ANIM_OFF     0x45F8Du

static int pe_revert_demon(void *player)
{
    void *demon = pe_demon_entity(player);
    int reverted = 0;
    if (!demon || !g_fn_demon_return_to_player) return 0;
    __try {
        *(uint8_t *)((uint8_t *)demon + SH_DEMON_RESTORE_PLAYER_ALIVE_OFF) = 1;
        *(uint8_t *)((uint8_t *)demon + SH_DEMON_DEATH_ANIM_STARTED_OFF) = 1;
        g_fn_demon_return_to_player(demon);
        reverted = 1;
    } __except (av_only(GetExceptionCode())) { reverted = 0; }
    if (!reverted) return 0;
    (void)sh_script_api_post(demon, "remove", NULL, 0);
    return 1;
}

static void *pe_become_demon(void *player, const char *entity_def, const sh_demon_become_opts *opts)
{
    const sh_script_engine *e = sh_script_api_engine();
    float pos[3] = { 0.0f, 0.0f, 0.0f };
    float ang[3] = { 0.0f, 0.0f, 0.0f };
    const char *why = NULL;
    void *demon = NULL;
    int ok = 0;

    if (!player || !entity_def || !entity_def[0] || !e || !e->spawn || !g_fn_demon_set_and_hide) return NULL;
    if (pe_demon_entity(player)) (void)pe_revert_demon(player);
    if (e->origin) (void)e->origin(player, pos);
    (void)pe_get_view_angles(player, ang);

    demon = e->spawn(entity_def, pos, ang[1], &why);
    if (!demon) return NULL;
    if (sh_script_api_kind(demon) != SH_SCRIPT_KIND_DEMON_PLAYER) {
        (void)sh_script_api_post(demon, "remove", NULL, 0);
        return NULL;
    }
    if (e->place) {
        double rad = (double)ang[1] * (3.14159265358979323846 / 180.0);
        float c = (float)cos(rad), s = (float)sin(rad);
        float axis[9] = { c, s, 0.0f, -s, c, 0.0f, 0.0f, 0.0f, 1.0f };
        (void)e->place(demon, pos, axis);
    }
    __try {
        int skip_spawn = !(opts && opts->spawn_state);
        uint8_t prev_poss = 0;
        if (skip_spawn) {
            prev_poss = *(const uint8_t *)((const uint8_t *)player + SH_PLAYER_POSSESSION_ANIM_OFF);
            *(uint8_t *)((uint8_t *)player + SH_PLAYER_POSSESSION_ANIM_OFF) = 1;
        }
        g_fn_demon_set_and_hide(demon, player);
        if (skip_spawn) {
            *(uint8_t *)((uint8_t *)player + SH_PLAYER_POSSESSION_ANIM_OFF) = prev_poss;
            if (g_fn_demon_fsm_set_state)
                (void)g_fn_demon_fsm_set_state((uint8_t *)demon + SH_DEMON_FSM_OFF, 0);
        }
        ok = 1;
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    if (!ok) return NULL;

    if (opts && opts->has_health && opts->health >= 1.0f && e->ai_set_health)
        (void)e->ai_set_health(demon, opts->health);
    if (opts && (opts->has_camera_distance || opts->has_fov)) {
        float dist = opts->has_camera_distance ? opts->camera_distance : 140.0f;
        (void)pe_set_demon_camera(demon, dist, 0, opts->has_fov, opts->fov, 0);
    } else {
        const void *vt = NULL;
        __try { vt = *(const void *const *)demon; } __except (av_only(GetExceptionCode())) { vt = NULL; }
        if (vt == (const void *)&g_demon_vt_raw[1])
            (void)pe_set_demon_camera(demon, 140.0f, 0, 0, 0.0f, 0);
    }
    return demon;
}

static const sh_script_player_engine k_player_engine = {
    pe_add_impulse, pe_set_velocity, pe_get_velocity,
    pe_set_gravity_vec, pe_set_gravity_scale, pe_get_gravity,
    pe_get_water_level, pe_set_water_level,
    pe_get_move_type, pe_set_noclip,
    pe_is_crouching, pe_is_on_ground,
    pe_get_view_angles,
    pe_play_3p_anim, pe_stop_3p_anim, pe_get_3p_anim_state,
    pe_set_body_yaw, pe_clear_body_yaw, pe_reset_3p,
    pe_set_view_kick, pe_get_view_kick, pe_reset_view_kick,
    pe_key_down, pe_invulnerability, pe_set_invulnerability,
    sh_skin_current, sh_skin_apply, sh_skin_available,
    pe_become_demon, pe_revert_demon, pe_demon_entity, pe_demon_owner,
    pe_set_demon_camera, pe_set_root_motion, pe_play_torso_anim,
    pe_set_view_angles
};

int sh_script_player_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerFilterUserCmd, &r) == SIG_OK)
        g_fn_filter = (filter_ucmd_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PhysicsPlayerEval, &r) == SIG_OK)
        g_fn_eval = (phys_eval_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PhysicsSetLinVel, &r) == SIG_OK)
        g_fn_set_vel = (set_lin_vel_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PhysicsSetGravity, &r) == SIG_OK)
        g_fn_set_grav = (set_gravity_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PhysicsApplyImpulse, &r) == SIG_OK)
        g_fn_impulse = (apply_impulse_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayThirdPersonAnim, &r) == SIG_OK)
        g_fn_play_3p = (play_3p_anim_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_HandleThirdPersonAnim, &r) == SIG_OK)
        g_fn_handle_3p = (handle_3p_anim_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_Apply3PAnimDeltas, &r) == SIG_OK)
        g_fn_apply_3p_deltas = (apply_3p_deltas_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_Set3PAnimDeltaFlags, &r) == SIG_OK)
        g_fn_set_3p_flags = (set_3p_delta_flags_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_AlignedEntityAlign, &r) == SIG_OK)
        g_fn_aligned_align = (aligned_align_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_AlignedEntityStopAnim, &r) == SIG_OK)
        g_fn_aligned_stop = (aligned_stop_anim_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_Md6LookupAnimAlias, &r) == SIG_OK)
        g_fn_md6_lookup = (md6_lookup_alias_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_PlayerUpdateWeaponKick, &r) == SIG_OK)
        g_fn_update_kick = (update_kick_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerCtor, &r) == SIG_OK)
        g_fn_demon_ctor = (demon_ctor_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerUpdateSpeed, &r) == SIG_OK)
        g_fn_demon_update_speed = (demon_update_speed_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerSetAndHide, &r) == SIG_OK)
        g_fn_demon_set_and_hide = (demon_set_and_hide_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerReturnToPlayer, &r) == SIG_OK)
        g_fn_demon_return_to_player = (demon_return_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerFsmSetState, &r) == SIG_OK)
        g_fn_demon_fsm_set_state = (demon_fsm_set_state_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_DemonPlayerPlayTorsoBlend, &r) == SIG_OK)
        g_fn_demon_torso_blend = (demon_torso_blend_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_AudioCookieNew, &r) == SIG_OK)
        g_fn_engine_new = (engine_op_new_fn)r.addr;
    install_concrete_demon_player(module_base);
    sh_script_player_set_engine(&k_player_engine);
    sh_script_player_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_BEFORE_PLAYER_INPUT, want_input_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_PLAYER_MOVE, want_move_hook);
    return (g_fn_filter && g_fn_eval) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
