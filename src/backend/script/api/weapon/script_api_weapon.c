/* script_api_weapon.c -- Scripted Weapon (SWEP) Lua bindings, 1P idHands enum
 * tables, map-end teardown tracking and fire-hook dispatch. Engine detours,
 * tracer/spread/parm registries and pure weapon rules live in script_weapon_hooks.c.
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <limits.h>
#include <float.h>
#include <stdlib.h>
#include <string.h>
#include "weapon_objects.h"
#ifndef SH_SCRIPT_PURE
#include "../../script_hook_sites.h"
#include "../../script_api_reflect.h"
#endif

#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#endif

static const sh_script_weapon_engine *g_we;
static int g_weap_registered;

static int l_set_first_person_weapon_tracers(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "set_first_person_weapon_tracers", 0, NULL);
    int visible;
    if (!lua_isboolean(L, 2)) return sh_script_refuse(L, "set_first_person_weapon_tracers needs true or false");
    visible = lua_toboolean(L, 2);
#ifndef SH_SCRIPT_PURE
    if (!visible && !sh_weap_want_tracer_hooks()) { lua_pushboolean(L, 0); return 1; }
#endif
    lua_pushboolean(L, sh_weapon_set_tracer_visibility(name, visible));
    return 1;
}

static int l_set_weapon_spread_response(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "set_weapon_spread_response", 0, NULL);
    double range = luaL_checknumber(L, 2);
    lua_Integer ticks = luaL_checkinteger(L, 3);
    double move_rate = luaL_optnumber(L, 4, 0), threshold = luaL_optnumber(L, 5, 0);
    if (lua_isnoneornil(L, 4) != lua_isnoneornil(L, 5) || !isfinite(move_rate) || move_rate < 0 ||
        move_rate > FLT_MAX || !isfinite(threshold) || threshold < 0 || threshold > FLT_MAX)
        return luaL_error(L, "Invalid movement spread rate or threshold");
    if (!isfinite(range) || range < 0 || range > FLT_MAX || ticks < 0 || ticks > INT_MAX)
        return luaL_error(L, "Invalid crouch spread range or recovery duration");
    lua_pushboolean(L, sh_weap_set_spread_response(name, (float)range, (int)ticks, (float)move_rate, (float)threshold));
    return 1;
}

void sh_script_weapon_set_engine(const sh_script_weapon_engine *engine) { g_we = engine; }

/* ================================================== idHands enum tables */

static const char *const k_hands_actions[] = {
    "none",                    /* 0  HANDSACTION_NONE */
    "idle",                    /* 1  HANDSACTION_IDLE */
    "force_idle",              /* 2  HANDSACTION_FORCE_IDLE */
    "fire",                    /* 3  HANDSACTION_FIRE */
    "ceasefire",               /* 4  HANDSACTION_CEASEFIRE */
    "dryfire",                 /* 5  HANDSACTION_DRYFIRE */
    "reload",                  /* 6  HANDSACTION_RELOAD */
    "melee",                   /* 7  HANDSACTION_MELEE */
    "melee_right",             /* 8  HANDSACTION_MELEE_RIGHT */
    "melee_left",              /* 9  HANDSACTION_MELEE_LEFT */
    "bringdown",               /* 10 HANDSACTION_BRINGDOWN */
    "bringup",                 /* 11 HANDSACTION_BRINGUP */
    "cookitem",                /* 12 HANDSACTION_COOKITEM */
    "throwitem",               /* 13 HANDSACTION_THROWITEM */
    "jump",                    /* 14 HANDSACTION_JUMP */
    "fall",                    /* 15 HANDSACTION_FALL */
    "custom_anim",             /* 16 HANDSACTION_CUSTOM_ANIM */
    "land_no_anim",            /* 17 HANDSACTION_LAND_NO_ANIM */
    "land_sm",                 /* 18 HANDSACTION_LAND_SM */
    "land_med",                /* 19 HANDSACTION_LAND_MED */
    "land_lg",                 /* 20 HANDSACTION_LAND_LG */
    "generic_hide",            /* 21 HANDSACTION_GENERIC_HIDE */
    "generic_hide_slow",       /* 22 HANDSACTION_GENERIC_HIDE_SLOW */
    "generic_hide_extra_slow", /* 23 HANDSACTION_GENERIC_HIDE_EXTRA_SLOW */
    "generic_unhide",          /* 24 HANDSACTION_GENERIC_UNHIDE */
    "chainsaw_pull_cord",      /* 25 HANDSACTION_CHAINSAW_PULL_CORD */
    "chainsaw_stab_from_cook", /* 26 HANDSACTION_CHAINSAW_STAB_FROM_COOK */
    "chainsaw_rev",            /* 27 HANDSACTION_CHAINSAW_REV */
    "chainsaw_stop_cutting",   /* 28 HANDSACTION_CHAINSAW_STOP_CUTTING */
    "chainsaw_stab",           /* 29 HANDSACTION_CHAINSAW_STAB */
    "chainsaw_stab_fail",      /* 30 HANDSACTION_CHAINSAW_STAB_FAIL */
    "enter_water",             /* 31 HANDSACTION_ENTER_WATER */
    "swim_forward",            /* 32 HANDSACTION_SWIM_FORWARD */
    "swim_backward",           /* 33 HANDSACTION_SWIM_BACKWARD */
    "swim_right",              /* 34 HANDSACTION_SWIM_RIGHT */
    "swim_left",               /* 35 HANDSACTION_SWIM_LEFT */
    "swim_up",                 /* 36 HANDSACTION_SWIM_UP */
    "swim_down",               /* 37 HANDSACTION_SWIM_DOWN */
    "exit_water",              /* 38 HANDSACTION_EXIT_WATER */
    "charge",                  /* 39 HANDSACTION_CHARGE */
    "virtual_gui_start",       /* 40 */
    "virtual_gui_stop",        /* 41 */
    "virtual_gui_left",        /* 42 */
    "virtual_gui_right",       /* 43 */
    "virtual_gui_up",          /* 44 */
    "virtual_gui_down",        /* 45 */
    "virtual_gui_page_up",     /* 46 */
    "virtual_gui_page_down",   /* 47 */
    "virtual_gui_page_left",   /* 48 */
    "virtual_gui_page_right",  /* 49 */
    "virtual_gui_click",       /* 50 */
    "virtual_gui_back",        /* 51 */
    "virtual_gui_accept",      /* 52 */
    "virtual_gui_cancel",      /* 53 */
    "virtual_gui_scroll_up",   /* 54 */
    "virtual_gui_scroll_down", /* 55 */
    "virtual_gui_button_press" /* 56 */
};

static const struct { const char *alias; int id; } k_hands_action_aliases[] = {
    { "mod_swap",   11 },
    { "swap",       11 },
    { "equip",      11 },
    { "deploy",     11 },
    { "raise",      11 },
    { "bring_up",   11 },
    { "holster",    10 },
    { "lower",      10 },
    { "bring_down", 10 },
    { "hide",       21 },
    { "unhide",     24 },
    { "show",       24 },
    { "alt_fire",   39 },
    { "alt_charge", 39 },
    { "dry_fire",    5 },
    { "cease_fire",  4 },
    { "throw",      13 },
    { "cook",       12 },
};

static const char *const k_hands_states[] = {
    "idle",                        /* 0  HANDSSTATE_IDLE */
    "reloading",                   /* 1  HANDSSTATE_RELOADING */
    "reloading_double",            /* 2  HANDSSTATE_RELOADING_DOUBLE */
    "fall_idle",                   /* 3  HANDSSTATE_FALL_IDLE */
    "throw_branch",                /* 4  HANDSSTATE_THROW_BRANCH */
    "throw_cook",                  /* 5  HANDSSTATE_THROW_COOK */
    "throw_cookinto",              /* 6  HANDSSTATE_THROW_COOKINTO */
    "hidden",                      /* 7  HANDSSTATE_HIDDEN */
    "looping_shoot_state",         /* 8  HANDSSTATE_LOOPING_SHOOT_STATE */
    "looping_dryfire_state",       /* 9  HANDSSTATE_LOOPING_DRYFIRE_STATE */
    "charge_idle",                 /* 10 HANDSSTATE_CHARGE_IDLE */
    "charge_looping_shoot_state",  /* 11 HANDSSTATE_CHARGE_LOOPING_SHOOT_STATE */
    "charge_looping_dryfire_state",/* 12 HANDSSTATE_CHARGE_LOOPING_DRYFIRE_STATE */
    "chainsaw_rev",                /* 13 HANDSSTATE_CHAINSAW_REV */
    "chainsaw_stab",               /* 14 HANDSSTATE_CHAINSAW_STAB */
    "swim_idle",                   /* 15 HANDSSTATE_SWIM_IDLE */
    "virtual_gui",                 /* 16 HANDSSTATE_VIRTUAL_GUI */
    "power_core_idle",             /* 17 HANDSSTATE_POWER_CORE_IDLE */
    "transitioning"                /* 18 HANDSSTATE_TRANSITIONING */
};

int sh_hands_parse_action(const char *name)
{
    size_t i;
    if (!name || !name[0]) return -1;
    if (!_strnicmp(name, "HANDSACTION_", 12)) name += 12;
    for (i = 0; i < sizeof k_hands_actions / sizeof k_hands_actions[0]; i++) {
        if (!_stricmp(name, k_hands_actions[i])) return (int)i;
    }
    for (i = 0; i < sizeof k_hands_action_aliases / sizeof k_hands_action_aliases[0]; i++) {
        if (!_stricmp(name, k_hands_action_aliases[i].alias)) return k_hands_action_aliases[i].id;
    }
    return -1;
}

const char *sh_hands_action_name(int action_id)
{
    if (action_id >= 0 && (size_t)action_id < sizeof k_hands_actions / sizeof k_hands_actions[0])
        return k_hands_actions[action_id];
    return "unknown";
}

const char *sh_hands_state_name(int state_id)
{
    if (state_id == -1) return "none";
    if (state_id >= 0 && (size_t)state_id < sizeof k_hands_states / sizeof k_hands_states[0])
        return k_hands_states[state_id];
    return "unknown";
}

/* ===================================== map-end teardown tracking (pure) */

#define SH_WEAP_MAX_SUBMESH_OVERRIDES 128
#define SH_WEAP_MAX_HANDS_PLAYERS     16
#define SH_WEAP_MAX_PENDING_TAKES     16
#define SH_WEAP_PENDING_TAKE_TTL      300
#define SH_SWAP_MAX_SUBMESHES         32
#define SH_WEAP_MAX_INTRO_OVERRIDES   16
#define SH_WEAP_INTRO_TTL_MS          3000u
#define SH_WEAP_MAX_PROP_SLOTS        64

typedef struct sh_weapon_prop_slot {
    int              in_use;
    uint32_t         spawn_id;
    char             weapon_decl[256];
    sh_node_prop_bag bag;
} sh_weapon_prop_slot;

static sh_weapon_prop_slot g_weapon_props[SH_WEAP_MAX_PROP_SLOTS];

void sh_weap_prop_bag_free(sh_node_prop_bag *bag)
{
    size_t i;
    if (!bag) return;
    for (i = 0; i < bag->count; i++) {
        free(bag->items[i].s);
    }
    free(bag->items);
    bag->items = NULL;
    bag->count = 0;
    bag->cap = 0;
}

int sh_weap_prop_bag_copy(sh_node_prop_bag *dst, const sh_node_prop_bag *src)
{
    size_t i;
    if (!dst) return 0;
    sh_weap_prop_bag_free(dst);
    if (!src || !src->count) return 1;
    dst->items = (sh_node_prop_entry *)calloc(src->count, sizeof *dst->items);
    if (!dst->items) return 0;
    dst->cap = src->count;
    for (i = 0; i < src->count; i++) {
        dst->items[i] = src->items[i];
        dst->items[i].s = NULL;
        if (src->items[i].s) {
            size_t n = strlen(src->items[i].s) + 1u;
            dst->items[i].s = (char *)malloc(n);
            if (!dst->items[i].s) {
                dst->count = i + 1;
                sh_weap_prop_bag_free(dst);
                return 0;
            }
            memcpy(dst->items[i].s, src->items[i].s, n);
        }
        dst->count = i + 1;
    }
    return 1;
}

typedef struct sh_intro_override {
    int         in_use;
    void       *player;         /* NULL = wildcard player */
    const void *weapon_decl;    /* NULL = match by weapon_name */
    const void *bound_weapon;   /* bound idWeapon* on first ShouldPlayIntroBringup query */
    char        weapon_name[256];
    int         mode;           /* SH_INTRO_FORCE_ON or SH_INTRO_FORCE_OFF */
    uint64_t    expires_ms;     /* 0 in pure mode -> no clock expiry */
} sh_intro_override;

static sh_intro_override g_intro_overrides[SH_WEAP_MAX_INTRO_OVERRIDES];
static int               g_intro_override_count;

static void recompute_intro_overrides(void)
{
    int i, n = 0;
    for (i = 0; i < SH_WEAP_MAX_INTRO_OVERRIDES; i++) {
        if (g_intro_overrides[i].in_use) n++;
    }
    g_intro_override_count = n;
}

static uint64_t intro_now_ms(void)
{
#ifndef SH_SCRIPT_PURE
    return (uint64_t)GetTickCount64();
#else
    return 0;
#endif
}

static int intro_name_matches(const char *armed, const char *actual)
{
    size_t al, bl;
    if (!armed || !armed[0]) return 1;
    if (!actual || !actual[0]) return 0;
    if (!_stricmp(armed, actual)) return 1;
    al = strlen(armed);
    bl = strlen(actual);
    if (bl > al && actual[bl - al - 1] == '/' && !_stricmp(actual + bl - al, armed)) return 1;
    if (al > bl && armed[al - bl - 1] == '/' && !_stricmp(armed + al - bl, actual)) return 1;
    return 0;
}

void sh_script_weapon_set_props(uint32_t spawn_id, const char *weapon_decl, const sh_node_prop_bag *bag)
{
    int i, idx = -1;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || !weapon_decl || !weapon_decl[0]) return;
    for (i = 0; i < SH_WEAP_MAX_PROP_SLOTS; i++) {
        if (g_weapon_props[i].in_use && g_weapon_props[i].spawn_id == spawn_id &&
            intro_name_matches(g_weapon_props[i].weapon_decl, weapon_decl)) {
            idx = i;
            break;
        }
        if (!g_weapon_props[i].in_use && idx < 0) idx = i;
    }
    if (idx < 0) idx = 0;
    sh_weap_prop_bag_free(&g_weapon_props[idx].bag);
    if (!bag || !bag->count) {
        g_weapon_props[idx].in_use = 0;
        g_weapon_props[idx].spawn_id = 0;
        g_weapon_props[idx].weapon_decl[0] = 0;
        return;
    }
    g_weapon_props[idx].in_use = 1;
    g_weapon_props[idx].spawn_id = spawn_id;
    strncpy_s(g_weapon_props[idx].weapon_decl, sizeof g_weapon_props[0].weapon_decl,
              weapon_decl, _TRUNCATE);
    if (!sh_weap_prop_bag_copy(&g_weapon_props[idx].bag, bag)) {
        g_weapon_props[idx].in_use = 0;
    }
}

const sh_node_prop_bag *sh_script_weapon_get_props(uint32_t spawn_id, const char *weapon_decl)
{
    int i;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || !weapon_decl || !weapon_decl[0]) return NULL;
    for (i = 0; i < SH_WEAP_MAX_PROP_SLOTS; i++) {
        if (g_weapon_props[i].in_use && g_weapon_props[i].spawn_id == spawn_id &&
            intro_name_matches(g_weapon_props[i].weapon_decl, weapon_decl)) {
            return &g_weapon_props[i].bag;
        }
    }
    return NULL;
}

void sh_script_weapon_copy_props(uint32_t spawn_id, const char *from_decl, const char *to_decl)
{
    const sh_node_prop_bag *src;
    sh_node_prop_bag tmp;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || !from_decl || !from_decl[0] || !to_decl || !to_decl[0]) return;
    if (!_stricmp(from_decl, to_decl)) return;
    src = sh_script_weapon_get_props(spawn_id, from_decl);
    if (!src || !src->count) return;
    memset(&tmp, 0, sizeof tmp);
    if (sh_weap_prop_bag_copy(&tmp, src)) {
        sh_script_weapon_set_props(spawn_id, to_decl, &tmp);
    }
    sh_weap_prop_bag_free(&tmp);
}

void sh_script_weapon_clear_props(void)
{
    int i;
    for (i = 0; i < SH_WEAP_MAX_PROP_SLOTS; i++) {
        sh_weap_prop_bag_free(&g_weapon_props[i].bag);
        g_weapon_props[i].in_use = 0;
        g_weapon_props[i].spawn_id = 0;
        g_weapon_props[i].weapon_decl[0] = 0;
    }
}

void sh_script_weapon_arm_intro(void *player, const void *weapon_decl, const char *weapon_name, int mode)
{
    int i, idx = -1;
    uint64_t now = intro_now_ms();
    if (mode != SH_INTRO_FORCE_ON && mode != SH_INTRO_FORCE_OFF) return;
    for (i = 0; i < SH_WEAP_MAX_INTRO_OVERRIDES; i++) {
        if (g_intro_overrides[i].in_use && now && g_intro_overrides[i].expires_ms &&
            now >= g_intro_overrides[i].expires_ms) {
            g_intro_overrides[i].in_use = 0;
        }
        if (g_intro_overrides[i].in_use && g_intro_overrides[i].player == player &&
            ((weapon_decl && g_intro_overrides[i].weapon_decl == weapon_decl) ||
             (weapon_name && weapon_name[0] && g_intro_overrides[i].weapon_name[0] &&
              !_stricmp(g_intro_overrides[i].weapon_name, weapon_name)))) {
            idx = i;
            break;
        }
        if (!g_intro_overrides[i].in_use && idx < 0) idx = i;
    }
    if (idx < 0) idx = 0;
    memset(&g_intro_overrides[idx], 0, sizeof g_intro_overrides[idx]);
    g_intro_overrides[idx].in_use = 1;
    g_intro_overrides[idx].player = player;
    g_intro_overrides[idx].weapon_decl = weapon_decl;
    if (weapon_name && weapon_name[0]) {
        strncpy_s(g_intro_overrides[idx].weapon_name, sizeof g_intro_overrides[0].weapon_name,
                  weapon_name, _TRUNCATE);
    }
    g_intro_overrides[idx].mode = mode;
    g_intro_overrides[idx].expires_ms = now ? (now + SH_WEAP_INTRO_TTL_MS) : 0;
    recompute_intro_overrides();
}

void sh_script_weapon_cancel_intro(void *player, const void *weapon_decl, const char *weapon_name)
{
    int i;
    if (!g_intro_override_count) return;
    for (i = 0; i < SH_WEAP_MAX_INTRO_OVERRIDES; i++) {
        if (!g_intro_overrides[i].in_use) continue;
        if (g_intro_overrides[i].player && player && g_intro_overrides[i].player != player) continue;
        if (weapon_decl && g_intro_overrides[i].weapon_decl && g_intro_overrides[i].weapon_decl != weapon_decl)
            continue;
        if (weapon_name && weapon_name[0] && g_intro_overrides[i].weapon_name[0] &&
            !intro_name_matches(g_intro_overrides[i].weapon_name, weapon_name))
            continue;
        g_intro_overrides[i].in_use = 0;
    }
    recompute_intro_overrides();
}

int sh_script_weapon_query_intro(void *player, const void *weapon, const void *weapon_decl, const char *weapon_name,
                                 int played_intro, int *out_mode, int *out_first_hit)
{
    int i, best = -1;
    uint64_t now = intro_now_ms();
    if (out_first_hit) *out_first_hit = 0;
    if (!g_intro_override_count) return 0;
    for (i = 0; i < SH_WEAP_MAX_INTRO_OVERRIDES; i++) {
        sh_intro_override *ov = &g_intro_overrides[i];
        int wep_match = 0;
        if (!ov->in_use) continue;
        if (now && ov->expires_ms && now >= ov->expires_ms) {
            ov->in_use = 0;
            continue;
        }
        if (ov->player && player && ov->player != player) continue;
        /* If an already-bound override sees a different weapon on the same player, retire it. */
        if (ov->bound_weapon && weapon && ov->bound_weapon != weapon) {
            if (!ov->player || !player || ov->player == player) {
                ov->in_use = 0;
            }
            continue;
        }
        if (ov->weapon_decl && weapon_decl && ov->weapon_decl == weapon_decl) {
            wep_match = 1;
        } else if (ov->weapon_name[0] && weapon_name && weapon_name[0] &&
                   intro_name_matches(ov->weapon_name, weapon_name)) {
            wep_match = 1;
        } else if (!ov->weapon_decl && !ov->weapon_name[0]) {
            wep_match = 1;
        }
        if (!wep_match) continue;
        if (best < 0 || (ov->player != NULL && g_intro_overrides[best].player == NULL)) {
            best = i;
        }
    }
    if (best >= 0) {
        sh_intro_override *ov = &g_intro_overrides[best];
        int mode = ov->mode;
        int first = (ov->bound_weapon == NULL) ? 1 : 0;
        if (mode == SH_INTRO_FORCE_ON && !first && played_intro) {
            /* Engine has already started bringup_intro and latched playedIntroBringUp=1. */
            ov->in_use = 0;
            recompute_intro_overrides();
            return 0;
        }
        if (first && weapon) {
            ov->bound_weapon = weapon;
            if (!ov->player && player) ov->player = player;
        }
        recompute_intro_overrides();
        if (out_mode) *out_mode = mode;
        if (out_first_hit) *out_first_hit = first;
        return 1;
    }
    recompute_intro_overrides();
    return 0;
}

int sh_script_weapon_consume_intro(void *player, const void *weapon_decl, const char *weapon_name, int *out_mode)
{
    int i, best = -1;
    uint64_t now = intro_now_ms();
    if (!g_intro_override_count) return 0;
    for (i = 0; i < SH_WEAP_MAX_INTRO_OVERRIDES; i++) {
        sh_intro_override *ov = &g_intro_overrides[i];
        int wep_match = 0;
        if (!ov->in_use) continue;
        if (now && ov->expires_ms && now >= ov->expires_ms) {
            ov->in_use = 0;
            continue;
        }
        if (ov->player && player && ov->player != player) continue;
        if (ov->weapon_decl && weapon_decl && ov->weapon_decl == weapon_decl) {
            wep_match = 1;
        } else if (ov->weapon_name[0] && weapon_name && weapon_name[0] &&
                   intro_name_matches(ov->weapon_name, weapon_name)) {
            wep_match = 1;
        } else if (!ov->weapon_decl && !ov->weapon_name[0]) {
            wep_match = 1;
        }
        if (!wep_match) continue;
        if (best < 0 || (ov->player != NULL && g_intro_overrides[best].player == NULL)) {
            best = i;
        }
    }
    if (best >= 0) {
        int mode = g_intro_overrides[best].mode;
        g_intro_overrides[best].in_use = 0;
        recompute_intro_overrides();
        if (out_mode) *out_mode = mode;
        return 1;
    }
    recompute_intro_overrides();
    return 0;
}

void sh_script_weapon_clear_intro_overrides(void)
{
    memset(g_intro_overrides, 0, sizeof g_intro_overrides);
    g_intro_override_count = 0;
}

int sh_script_weapon_intro_override_count(void)
{
    return g_intro_override_count;
}

typedef struct sh_swap_submesh_entry {
    char name[128];
    int  visible;
} sh_swap_submesh_entry;

typedef struct sh_submesh_override {
    uint32_t spawn_id;
    int      slot;
    char     mesh_name[128];
    int      orig_visible;
} sh_submesh_override;

typedef struct sh_pending_take {
    int      in_use;
    uint32_t spawn_id;
    void    *old_wep;
    void    *old_decl;
    char     old_name[256];
    int      ticks;
} sh_pending_take;

typedef struct sh_pending_swap {
    int                   in_use;
    uint32_t              spawn_id;
    char                  target_name[256];
    int                   has_ammo;
    sh_weapon_ammo_info   saved_ammo;
    sh_swap_submesh_entry meshes[SH_SWAP_MAX_SUBMESHES];
    int                   nmeshes;
    int                   has_action;
    sh_hands_action_req   act_req;
    char                  act_subweb[128];
    char                  act_state[128];
    int                   ticks;
} sh_pending_swap;

static sh_submesh_override g_submesh_overrides[SH_WEAP_MAX_SUBMESH_OVERRIDES];
static int                 g_submesh_override_count;

static uint32_t g_hands_dirty_sids[SH_WEAP_MAX_HANDS_PLAYERS];
static int      g_hands_dirty_count;

static sh_pending_take g_pending_takes[SH_WEAP_MAX_PENDING_TAKES];
static int             g_pending_take_count;

static sh_pending_swap g_pending_swaps[SH_WEAP_MAX_PENDING_TAKES];
static int             g_pending_swap_count;

/* The host drives authoritative reload actions for every player. Presentation
 * controls and client-predicted hands belong to this machine's viewpoint. */
static int local_weapon_view(void *ply)
{
    return ply && ply == sh_script_api_local_player();
}

static int may_drive_hands(void *ply)
{
    return ply && (sh_script_realm() != SH_API_REALM_CLIENT || local_weapon_view(ply));
}

static int apply_tracked_submesh(void *ply, uint32_t sid, int slot, const char *mesh_name, int visible);
static int apply_tracked_hands_action(void *ply, uint32_t sid, const sh_hands_action_req *req);

uint32_t sh_weap_player_spawn_id(void *ply)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!ply || !e || !e->spawn_id) return SH_SCRIPT_SPAWN_ID_NONE;
    return e->spawn_id(ply);
}

static void recompute_pending_takes(void)
{
    int i, n = 0;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_takes[i].in_use) n++;
    }
    g_pending_take_count = n;
}

int sh_script_weapon_queue_take(uint32_t spawn_id, void *old_wep, void *old_decl, const char *old_name)
{
    int i, free_idx = -1;
    if (sh_script_realm() != SH_API_REALM_SERVER || spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    if (!old_decl && (!old_name || !old_name[0])) return 0;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_takes[i].in_use) {
            if (g_pending_takes[i].spawn_id == spawn_id &&
                ((old_decl && g_pending_takes[i].old_decl == old_decl) ||
                 (old_name && old_name[0] && g_pending_takes[i].old_name[0] &&
                  !_stricmp(g_pending_takes[i].old_name, old_name)))) {
                g_pending_takes[i].old_wep = old_wep;
                g_pending_takes[i].ticks = 0;
                return 1;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (free_idx < 0) return 0;
    memset(&g_pending_takes[free_idx], 0, sizeof g_pending_takes[free_idx]);
    g_pending_takes[free_idx].in_use = 1;
    g_pending_takes[free_idx].spawn_id = spawn_id;
    g_pending_takes[free_idx].old_wep = old_wep;
    g_pending_takes[free_idx].old_decl = old_decl;
    if (old_name && old_name[0]) {
        strncpy_s(g_pending_takes[free_idx].old_name, sizeof g_pending_takes[0].old_name, old_name, _TRUNCATE);
    }
    g_pending_takes[free_idx].ticks = 0;
    recompute_pending_takes();
    return 1;
}

void sh_script_weapon_cancel_take(uint32_t spawn_id, void *wep, void *decl, const char *name)
{
    int i;
    if (!g_pending_take_count || spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (!g_pending_takes[i].in_use || g_pending_takes[i].spawn_id != spawn_id) continue;
        if ((wep && g_pending_takes[i].old_wep == wep) ||
            (decl && g_pending_takes[i].old_decl == decl) ||
            (name && name[0] && g_pending_takes[i].old_name[0] &&
             !_stricmp(g_pending_takes[i].old_name, name))) {
            g_pending_takes[i].in_use = 0;
        }
    }
    recompute_pending_takes();
}

int sh_script_weapon_pending_takes(void)
{
    return g_pending_take_count;
}

typedef struct sh_pending_idle_return {
    int      in_use;
    uint32_t spawn_id;
    char     subweb[128];
    char     state[128];
    int      ticks;
} sh_pending_idle_return;

static sh_pending_idle_return g_pending_idle_returns[SH_WEAP_MAX_PENDING_TAKES];
static int                    g_pending_idle_count;

static void recompute_pending_idle(void)
{
    int i, n = 0;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_idle_returns[i].in_use) n++;
    }
    g_pending_idle_count = n;
}

static void update_pending_idle_return(uint32_t spawn_id, const char *subweb, const char *state)
{
    int i, idx = -1;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_idle_returns[i].in_use && g_pending_idle_returns[i].spawn_id == spawn_id) {
            if (!state) {
                g_pending_idle_returns[i].in_use = 0;
                recompute_pending_idle();
                return;
            }
            idx = i;
            break;
        }
        if (!g_pending_idle_returns[i].in_use && idx < 0) idx = i;
    }
    if (!state) return;
    if (idx < 0) idx = 0;
    memset(&g_pending_idle_returns[idx], 0, sizeof g_pending_idle_returns[idx]);
    g_pending_idle_returns[idx].in_use = 1;
    g_pending_idle_returns[idx].spawn_id = spawn_id;
    if (subweb && subweb[0] && !(subweb[0] == '*' && !subweb[1])) {
        strncpy_s(g_pending_idle_returns[idx].subweb, sizeof g_pending_idle_returns[0].subweb, subweb, _TRUNCATE);
    }
    strncpy_s(g_pending_idle_returns[idx].state, sizeof g_pending_idle_returns[0].state, state, _TRUNCATE);
    g_pending_idle_returns[idx].ticks = 0;
    recompute_pending_idle();
}

static void recompute_pending_swaps(void)
{
    int i, n = 0;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_swaps[i].in_use) n++;
    }
    g_pending_swap_count = n;
}

static void cancel_pending_swap(uint32_t spawn_id)
{
    int i;
    if (!g_pending_swap_count || spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_swaps[i].in_use && g_pending_swaps[i].spawn_id == spawn_id)
            g_pending_swaps[i].in_use = 0;
    }
    recompute_pending_swaps();
}

static int queue_pending_swap(uint32_t spawn_id, const char *target_name,
                              int has_ammo, const sh_weapon_ammo_info *saved_ammo,
                              const sh_swap_submesh_entry *meshes, int nmeshes,
                              int has_action, const sh_hands_action_req *act_req,
                              const char *act_subweb, const char *act_state)
{
    int i, idx = -1;
    sh_pending_swap *ps;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || !target_name || !target_name[0]) return 0;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_swaps[i].in_use && g_pending_swaps[i].spawn_id == spawn_id) { idx = i; break; }
        if (!g_pending_swaps[i].in_use && idx < 0) idx = i;
    }
    if (idx < 0) return 0;
    ps = &g_pending_swaps[idx];
    memset(ps, 0, sizeof *ps);
    ps->in_use = 1;
    ps->spawn_id = spawn_id;
    strncpy_s(ps->target_name, sizeof ps->target_name, target_name, _TRUNCATE);
    if (has_ammo && saved_ammo) {
        ps->has_ammo = 1;
        ps->saved_ammo = *saved_ammo;
    }
    if (meshes && nmeshes > 0) {
        if (nmeshes > SH_SWAP_MAX_SUBMESHES) nmeshes = SH_SWAP_MAX_SUBMESHES;
        memcpy(ps->meshes, meshes, (size_t)nmeshes * sizeof *meshes);
        ps->nmeshes = nmeshes;
    }
    if (has_action && act_req) {
        ps->has_action = 1;
        ps->act_req = *act_req;
        if (act_subweb && act_subweb[0]) {
            strncpy_s(ps->act_subweb, sizeof ps->act_subweb, act_subweb, _TRUNCATE);
            ps->act_req.subweb = ps->act_subweb;
        }
        if (act_state && act_state[0]) {
            strncpy_s(ps->act_state, sizeof ps->act_state, act_state, _TRUNCATE);
            ps->act_req.state = ps->act_state;
        }
    }
    ps->ticks = 0;
    recompute_pending_swaps();
    return 1;
}

int sh_script_weapon_pending_swaps(void)
{
    return g_pending_swap_count;
}

/* A deferred variant change carries counts and may remove an inventory
 * item. Recheck the realm and live owner at the point of mutation. */
static int pending_inventory_owner(void *ply, uint32_t sid)
{
    float health, maximum;
    return sh_script_realm() == SH_API_REALM_SERVER && ply &&
           sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER && sh_weap_player_spawn_id(ply) == sid &&
           (!sh_script_api_health(ply, &health, &maximum) || health > 0);
}

void sh_script_weapon_tick(void)
{
    const sh_script_engine *e;
    int i;
    if (!g_pending_take_count && !g_pending_swap_count && !g_pending_idle_count) return;
    e = sh_script_api_engine();
    if (!e || !e->resolve) return;
    for (i = 0; g_pending_take_count && i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        sh_pending_take *pt = &g_pending_takes[i];
        void *ply;
        int switched = 0;
        if (!pt->in_use) continue;
        ply = e->resolve(pt->spawn_id);
        if (!pending_inventory_owner(ply, pt->spawn_id)) {
            pt->in_use = 0;
            continue;
        }
        pt->ticks++;
#ifndef SH_SCRIPT_PURE
        if (pt->old_wep) {
            void *cur = sh_weap_player_equipped(ply);
            if (cur && cur != pt->old_wep) switched = 1;
        }
#endif
        if (!switched && pt->old_name[0] && g_we && g_we->active_weapon) {
            char cur_name[256] = "";
            if (g_we->active_weapon(ply, cur_name, sizeof cur_name) && cur_name[0] &&
                _stricmp(cur_name, pt->old_name) != 0) {
                switched = 1;
            }
        }
        if (switched) {
            if (g_we && g_we->remove_weapon) {
                (void)g_we->remove_weapon(ply, pt->old_name[0] ? pt->old_name : NULL, pt->old_decl);
            }
            pt->in_use = 0;
        } else if (pt->ticks >= SH_WEAP_PENDING_TAKE_TTL) {
            pt->in_use = 0;
        }
    }
    for (i = 0; g_pending_swap_count && i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        sh_pending_swap *ps = &g_pending_swaps[i];
        void *ply;
        char cur_name[256] = "";
        int equipped = 0;
        if (!ps->in_use) continue;
        ply = e->resolve(ps->spawn_id);
        if (!pending_inventory_owner(ply, ps->spawn_id)) {
            ps->in_use = 0;
            continue;
        }
        ps->ticks++;
        if (g_we && g_we->active_weapon && g_we->active_weapon(ply, cur_name, sizeof cur_name) &&
            cur_name[0] && !_stricmp(cur_name, ps->target_name)) {
            int ready = 1;
            if (g_we->hands_state) {
                sh_hands_state_info hs;
                memset(&hs, 0, sizeof hs);
                if (g_we->hands_state(ply, &hs)) {
                    /* HandsSelectWeapon(..., instant=1) queues pending_action=HANDSACTION_BRINGDOWN(10)
                     * and only transitions idHands' animWeb into the new subweb after bringdown completes.
                     * Wait until bringdown clears and the subweb matches (with a bounded timeout). */
                    if (hs.pending_action_id == 10 || hs.pending_action_id == 11) {
                        ready = 0;
                    } else if (hs.node[0] && _strnicmp(hs.node, "bringdown", 9) == 0 && ps->ticks < 45) {
                        ready = 0;
                    } else if (ps->has_action && ps->act_req.kind == SH_HANDS_REQ_ANIMWEB_STATE &&
                               ps->act_subweb[0] && hs.subweb[0] &&
                               _stricmp(hs.subweb, ps->act_subweb) != 0 && ps->ticks < 45) {
                        ready = 0;
                    }
                }
            }
            if (ready) equipped = 1;
        }
        if (equipped) {
            int m;
            if (ps->has_ammo && g_we && g_we->set_weapon_ammo) {
                (void)g_we->set_weapon_ammo(ply, NULL, ps->saved_ammo.count);
                if (ps->saved_ammo.separate_reserve || ps->saved_ammo.reserve != ps->saved_ammo.count) {
                    (void)g_we->set_weapon_ammo(ply, "reserve", ps->saved_ammo.reserve);
                }
            }
            for (m = 0; m < ps->nmeshes; m++) {
                (void)apply_tracked_submesh(ply, ps->spawn_id, SH_HANDS_SLOT_RIGHT,
                                            ps->meshes[m].name, ps->meshes[m].visible);
            }
            if (ps->has_action) {
                int act_ok = apply_tracked_hands_action(ply, ps->spawn_id, &ps->act_req);
#if !defined(SH_SCRIPT_PURE) && defined(SH_DIAG)
                {
                    char msg[320];
                    _snprintf_s(msg, sizeof msg, _TRUNCATE,
                                "SCRIPTS: pending swap fired action subweb=%s state=%s ok=%d ticks=%d",
                                ps->act_subweb, ps->act_state, act_ok, ps->ticks);
                    backend_log(msg);
                }
#else
                (void)act_ok;
#endif
            }
            ps->in_use = 0;
        } else if (ps->ticks >= SH_WEAP_PENDING_TAKE_TTL) {
            ps->in_use = 0;
        }
    }
    for (i = 0; g_pending_idle_count && i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        sh_pending_idle_return *ir = &g_pending_idle_returns[i];
        void *ply;
        sh_hands_state_info hs;
        if (!ir->in_use) continue;
        ply = e->resolve(ir->spawn_id);
        if (!may_drive_hands(ply) || sh_script_api_kind(ply) != SH_SCRIPT_KIND_PLAYER) {
            ir->in_use = 0;
            continue;
        }
        ir->ticks++;
        if (ir->ticks < 6) continue;
        memset(&hs, 0, sizeof hs);
        if (g_we && g_we->hands_state && g_we->hands_play_action && g_we->hands_state(ply, &hs)) {
            int sw_ok = (!ir->subweb[0] || (hs.subweb[0] && !_stricmp(hs.subweb, ir->subweb)));
            if (sw_ok && hs.node[0] && !_stricmp(hs.node, ir->state)) {
                /* Once animWeb enters the one-shot state (past its entry blend), set
                 * destNode="idle" with flags=0, blend_frames=-1 so idAnimWeb plays the
                 * clip through to its sourceEndRelative edge and blends cleanly back to
                 * HANDSSTATE_IDLE instead of clamping on the final frame. */
                sh_hands_action_req idle_req;
                int id_ok;
                memset(&idle_req, 0, sizeof idle_req);
                idle_req.kind = SH_HANDS_REQ_ANIMWEB_STATE;
                idle_req.subweb = hs.subweb[0] ? hs.subweb : ir->subweb;
                idle_req.state = "idle";
                idle_req.flags = 0;
                idle_req.blend_frames = -1;
                id_ok = g_we->hands_play_action(ply, &idle_req);
#if !defined(SH_SCRIPT_PURE) && defined(SH_DIAG)
                {
                    char msg[320];
                    _snprintf_s(msg, sizeof msg, _TRUNCATE,
                                "SCRIPTS: pending idle return fired subweb=%s from=%s ok=%d ticks=%d",
                                idle_req.subweb ? idle_req.subweb : "", ir->state, id_ok, ir->ticks);
                    backend_log(msg);
                }
#else
                (void)id_ok;
#endif
                ir->in_use = 0;
                continue;
            }
        }
        if (ir->ticks >= 180) {
#if !defined(SH_SCRIPT_PURE) && defined(SH_DIAG)
            {
                char msg[320];
                _snprintf_s(msg, sizeof msg, _TRUNCATE,
                            "SCRIPTS: pending idle return expired want=%s/%s got=%s/%s state=%d",
                            ir->subweb, ir->state, hs.subweb, hs.node, hs.state_id);
                backend_log(msg);
            }
#endif
            ir->in_use = 0;
        }
    }
    recompute_pending_takes();
    recompute_pending_swaps();
    recompute_pending_idle();
}

static void track_submesh_override(uint32_t sid, int slot, const char *mesh_name, int orig_visible)
{
    int i;
    if (sid == SH_SCRIPT_SPAWN_ID_NONE || !mesh_name || !mesh_name[0]) return;
    for (i = 0; i < g_submesh_override_count; i++) {
        if (g_submesh_overrides[i].spawn_id == sid &&
            g_submesh_overrides[i].slot == slot &&
            !_stricmp(g_submesh_overrides[i].mesh_name, mesh_name)) {
            return; /* Keep earliest pre-script visibility for map-end restore. */
        }
    }
    if (g_submesh_override_count >= SH_WEAP_MAX_SUBMESH_OVERRIDES) return;
    g_submesh_overrides[g_submesh_override_count].spawn_id = sid;
    g_submesh_overrides[g_submesh_override_count].slot = slot;
    strncpy_s(g_submesh_overrides[g_submesh_override_count].mesh_name,
              sizeof g_submesh_overrides[0].mesh_name, mesh_name, _TRUNCATE);
    g_submesh_overrides[g_submesh_override_count].orig_visible = orig_visible ? 1 : 0;
    g_submesh_override_count++;
}

static void track_hands_dirty(uint32_t sid)
{
    int i;
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return;
    for (i = 0; i < g_hands_dirty_count; i++) {
        if (g_hands_dirty_sids[i] == sid) return;
    }
    if (g_hands_dirty_count < SH_WEAP_MAX_HANDS_PLAYERS) {
        g_hands_dirty_sids[g_hands_dirty_count++] = sid;
    }
}

static int apply_tracked_submesh(void *ply, uint32_t sid, int slot, const char *mesh_name, int visible)
{
    int prev = visible ? 0 : 1;
    if (!local_weapon_view(ply) || !g_we || !g_we->weapon_set_submesh || !mesh_name || !mesh_name[0]) return 0;
    if (!g_we->weapon_set_submesh(ply, slot, mesh_name, visible ? 1 : 0, &prev)) return 0;
    track_submesh_override(sid, slot, mesh_name, prev);
    return 1;
}

static int apply_tracked_hands_action(void *ply, uint32_t sid, const sh_hands_action_req *req)
{
    if (!may_drive_hands(ply) || !g_we || !req) return 0;
    if (req->kind == SH_HANDS_REQ_CLEAR) {
        if (g_we->hands_clear_action) return g_we->hands_clear_action(ply);
        if (g_we->hands_play_action)  return g_we->hands_play_action(ply, req);
        return 0;
    }
    if (!g_we->hands_play_action) return 0;
    if (!g_we->hands_play_action(ply, req)) return 0;
    track_hands_dirty(sid);
    if (req->kind == SH_HANDS_REQ_ANIMWEB_STATE && req->state && req->state[0] &&
        (req->hold_state || _stricmp(req->state, "idle") != 0)) {
        update_pending_idle_return(sid, req->subweb, req->hold_state ? NULL : req->state);
    }
    return 1;
}

static void carried_reset(void);

void sh_script_weapon_reset(void)
{
#ifndef SH_SCRIPT_PURE
    sh_weap_restore_pickup_slots();
#endif
    carried_reset();
    sh_weapon_clear_tracer_visibility(NULL);
    sh_weap_clear_spread_responses(NULL);
    sh_weap_clear_parm_overrides();
    const sh_script_engine *e = sh_script_api_engine();
    int i;
#ifdef SH_DIAG
    sh_weap_reset_diag_tracer_log();
#endif
    if (e && e->resolve && g_we) {
        if (g_we->weapon_set_submesh) {
            for (i = g_submesh_override_count - 1; i >= 0; i--) {
                void *ply = e->resolve(g_submesh_overrides[i].spawn_id);
                if (local_weapon_view(ply) && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER) {
                    (void)g_we->weapon_set_submesh(ply, g_submesh_overrides[i].slot,
                                                   g_submesh_overrides[i].mesh_name,
                                                   g_submesh_overrides[i].orig_visible, NULL);
                }
            }
        }
        if (g_we->hands_clear_action) {
            for (i = 0; i < g_hands_dirty_count; i++) {
                void *ply = e->resolve(g_hands_dirty_sids[i]);
                if (may_drive_hands(ply) && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER) {
                    (void)g_we->hands_clear_action(ply);
                }
            }
        }
    }
    g_submesh_override_count = 0;
    g_hands_dirty_count = 0;
    memset(g_pending_takes, 0, sizeof g_pending_takes);
    g_pending_take_count = 0;
    memset(g_pending_swaps, 0, sizeof g_pending_swaps);
    g_pending_swap_count = 0;
    memset(g_pending_idle_returns, 0, sizeof g_pending_idle_returns);
    g_pending_idle_count = 0;
    sh_script_weapon_clear_intro_overrides();
    sh_script_weapon_clear_props();
}

/* ======================================================== Lua methods */

static void *check_player_weap(lua_State *L, int arg, const char *call)
{
    void *ent = sh_script_api_entity(L, arg, call, NULL);
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER) return NULL;
    return ent;
}

static int parse_hands_slot(lua_State *L, int arg, const char *call, int allow_hands)
{
    const char *s;
    if (lua_isnoneornil(L, arg)) return SH_HANDS_SLOT_RIGHT;
    s = sh_script_api_check_text(L, arg, call, "slot", 32);
    if (!_stricmp(s, "right") || !_stricmp(s, "weapon") || !_stricmp(s, "primary")) return SH_HANDS_SLOT_RIGHT;
    if (!_stricmp(s, "left") || !_stricmp(s, "offhand")) return SH_HANDS_SLOT_LEFT;
    if (!_stricmp(s, "head")) return SH_HANDS_SLOT_HEAD;
    if (allow_hands && (!_stricmp(s, "hands") || !_stricmp(s, "arms"))) return SH_HANDS_SLOT_HANDS;
    return luaL_error(L, "%s does not recognize slot '%s'", call, s);
}

/* Parse an action argument (string or integer) plus optional opts table into req.
 * All Lua validation happens here, before any engine call. */
static int hands_interrupt_option(lua_State *L, int opts, const char *field, const char *call, int fallback)
{
    int value = fallback;
    lua_getfield(L, opts, field);
    if (!lua_isnil(L, -1)) {
        lua_Integer n = luaL_checkinteger(L, -1);
        if (n < 0 || n > 2) luaL_error(L, "%s needs opts.%s between 0 and 2", call, field);
        value = (int)n;
    }
    lua_pop(L, 1);
    return value;
}

static void parse_hands_action_args(lua_State *L, int act_arg, int opts_arg, const char *call,
                                    sh_hands_action_req *req, char subweb_buf[128], char state_buf[128])
{
    int t;
    memset(req, 0, sizeof *req);
    req->blend_frames = -1;
    subweb_buf[0] = 0;
    state_buf[0] = 0;

    if (!lua_isnoneornil(L, opts_arg)) {
        if (!lua_istable(L, opts_arg))
            luaL_error(L, "%s needs opts as a table, got %s", call, luaL_typename(L, opts_arg));
        lua_getfield(L, opts_arg, "clear");
        if (lua_toboolean(L, -1)) {
            lua_pop(L, 1);
            req->kind = SH_HANDS_REQ_CLEAR;
            return;
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_arg, "flags");
        if (!lua_isnil(L, -1)) {
            if (!lua_isnumber(L, -1)) luaL_error(L, "%s needs opts.flags as a number", call);
            req->flags = (int)lua_tointeger(L, -1);
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_arg, "blend_frames");
        if (!lua_isnil(L, -1)) {
            if (!lua_isnumber(L, -1)) luaL_error(L, "%s needs opts.blend_frames as a number", call);
            req->blend_frames = (int)lua_tointeger(L, -1);
        }
        lua_pop(L, 1);

        req->flags = hands_interrupt_option(L, opts_arg, "interrupt_path", call, req->flags);
        req->blend_frames = hands_interrupt_option(L, opts_arg, "interrupt_blend", call, req->blend_frames);
        lua_getfield(L, opts_arg, "return_to_idle");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TBOOLEAN);
            req->hold_state = !lua_toboolean(L, -1);
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_arg, "subweb");
        if (!lua_isnil(L, -1)) {
            const char *sw = lua_tostring(L, -1);
            if (!lua_isstring(L, -1) || !sw || !sw[0])
                luaL_error(L, "%s needs opts.subweb as a non-empty string", call);
            strncpy_s(subweb_buf, 128, sw, _TRUNCATE);
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_arg, "custom_anim");
        if (!lua_isnil(L, -1)) {
            if (!lua_isnumber(L, -1)) luaL_error(L, "%s needs opts.custom_anim as a number", call);
            req->custom_anim = (int)lua_tointeger(L, -1);
            req->kind = SH_HANDS_REQ_CUSTOM_ANIM;
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_arg, "custom_weapon_anim");
        if (!lua_isnil(L, -1)) {
            if (!lua_isnumber(L, -1)) luaL_error(L, "%s needs opts.custom_weapon_anim as a number", call);
            req->custom_weapon_anim = (int)lua_tointeger(L, -1);
            req->kind = SH_HANDS_REQ_CUSTOM_ANIM;
        }
        lua_pop(L, 1);
    }

    t = lua_type(L, act_arg);
    if (t == LUA_TNUMBER) {
        lua_Integer id = lua_tointeger(L, act_arg);
        if (id < 0 || id >= (lua_Integer)(sizeof k_hands_actions / sizeof k_hands_actions[0]))
            luaL_error(L, "%s action id %d is out of range (0..%d)", call, (int)id,
                       (int)(sizeof k_hands_actions / sizeof k_hands_actions[0]) - 1);
        if (req->kind != SH_HANDS_REQ_CUSTOM_ANIM) {
            req->kind = SH_HANDS_REQ_PENDING_ACTION;
            req->action_id = (int)id;
        }
        return;
    }
    if (t == LUA_TSTRING) {
        const char *s = lua_tostring(L, act_arg);
        const char *slash;
        int parsed;
        if (!s || !s[0]) luaL_error(L, "%s needs a non-empty action name", call);
        if (!_stricmp(s, "clear")) {
            req->kind = SH_HANDS_REQ_CLEAR;
            return;
        }
        slash = strchr(s, '/');
        if (slash && slash > s && slash[1]) {
            size_t sw_len = (size_t)(slash - s);
            if (sw_len >= 128) sw_len = 127;
            memcpy(subweb_buf, s, sw_len);
            subweb_buf[sw_len] = 0;
            strncpy_s(state_buf, 128, slash + 1, _TRUNCATE);
            req->kind = SH_HANDS_REQ_ANIMWEB_STATE;
            req->subweb = subweb_buf;
            req->state = state_buf;
            return;
        }
        if (subweb_buf[0]) {
            strncpy_s(state_buf, 128, s, _TRUNCATE);
            req->kind = SH_HANDS_REQ_ANIMWEB_STATE;
            req->subweb = subweb_buf;
            req->state = state_buf;
            return;
        }
        parsed = sh_hands_parse_action(s);
        if (parsed < 0) luaL_error(L, "%s does not recognize action '%s'", call, s);
        if (req->kind != SH_HANDS_REQ_CUSTOM_ANIM) {
            req->kind = SH_HANDS_REQ_PENDING_ACTION;
            req->action_id = parsed;
        }
        return;
    }
    luaL_error(L, "%s needs an action name or integer, got %s", call, luaL_typename(L, act_arg));
}

static int l_active_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "active_weapon");
    char name[256];
    if (!ply || !g_we || !g_we->active_weapon || !g_we->active_weapon(ply, name, sizeof name) || !name[0]) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, name);
    return 1;
}

static int l_has_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "has_weapon");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "has_weapon", 1, &is_game);
    int has = 0;
    (void)is_game;
    if (ply && g_we) {
        if (g_we->has_weapon) {
            has = g_we->has_weapon(ply, def) ? 1 : 0;
        } else if (g_we->active_weapon) {
            char cur[256] = "";
            if (g_we->active_weapon(ply, cur, sizeof cur) && cur[0] && !_stricmp(cur, def)) has = 1;
        }
    }
    lua_pushboolean(L, has);
    return 1;
}

static int l_weapons(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapons");
    char names[64][256];
    int n = 0, i;
    if (ply && g_we) {
        if (g_we->weapons) {
            n = g_we->weapons(ply, names, 64);
            if (n < 0) n = 0;
            if (n > 64) n = 64;
        } else if (g_we->active_weapon && g_we->active_weapon(ply, names[0], sizeof names[0]) && names[0][0]) {
            n = 1;
        }
    }
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++) {
        lua_pushstring(L, names[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int l_give_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "give_weapon");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "give_weapon", 1, &is_game);
    int has_intro = 0, play_intro = 0;
    int has_select = 0, want_select = 0;
    int has_ammo = 0, ammo_val = 0;
    int ok = 0;
    (void)is_game;
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_istable(L, 3))
            luaL_error(L, "give_weapon needs opts as a table, got %s", luaL_typename(L, 3));
        lua_getfield(L, 3, "play_intro");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1))
                luaL_error(L, "give_weapon needs opts.play_intro as a boolean");
            has_intro = 1;
            play_intro = lua_toboolean(L, -1) ? 1 : 0;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "select");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1))
                luaL_error(L, "give_weapon needs opts.select as a boolean");
            has_select = 1;
            want_select = lua_toboolean(L, -1) ? 1 : 0;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "ammo");
        if (!lua_isnil(L, -1)) {
            double v;
            if (!lua_isnumber(L, -1))
                luaL_error(L, "give_weapon needs opts.ammo as a number");
            v = lua_tonumber(L, -1);
            if (!isfinite(v) || v < 0.0 || v > INT_MAX)
                luaL_error(L, "give_weapon needs a non-negative engine ammo count");
            has_ammo = 1;
            ammo_val = (int)v;
        }
        lua_pop(L, 1);
    }
    if (!has_select && has_intro && play_intro) want_select = 1;
    if (ply && g_we && g_we->give_weapon) {
        if (has_intro) {
            sh_script_weapon_arm_intro(ply, NULL, def, play_intro ? SH_INTRO_FORCE_ON : SH_INTRO_FORCE_OFF);
        }
        ok = g_we->give_weapon(ply, def);
        if (!ok && has_intro) {
            sh_script_weapon_cancel_intro(ply, NULL, def);
        }
        if (ok) {
            if (has_ammo) {
                if (g_we->set_weapon_ammo_for)
                    (void)g_we->set_weapon_ammo_for(ply, def, NULL, ammo_val);
                else if (g_we->set_weapon_ammo)
                    (void)g_we->set_weapon_ammo(ply, NULL, ammo_val);
            }
            if (want_select && g_we->select_weapon) {
                (void)g_we->select_weapon(ply, def);
            }
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

static int l_take_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "take_weapon");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "take_weapon", 1, &is_game);
    (void)is_game;
    lua_pushboolean(L, (ply && g_we && g_we->remove_weapon) ? g_we->remove_weapon(ply, def, NULL) : 0);
    return 1;
}

static int l_select_weapon(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "select_weapon");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "select_weapon", 1, &is_game);
    (void)is_game;
    lua_pushboolean(L, (ply && g_we && g_we->select_weapon) ? g_we->select_weapon(ply, def) : 0);
    return 1;
}

static int l_has_perk(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "has_perk");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "has_perk", 1, &is_game);
    (void)is_game;
    lua_pushboolean(L, (ply && g_we && g_we->has_perk) ? (g_we->has_perk(ply, def) ? 1 : 0) : 0);
    return 1;
}

static int l_perk_active(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "perk_active");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "perk_active", 1, &is_game);
    (void)is_game;
    lua_pushboolean(L, (ply && g_we && g_we->perk_active) ? (g_we->perk_active(ply, def) ? 1 : 0) : 0);
    return 1;
}

static int l_hands_play_action(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "hands_play_action");
    sh_hands_action_req req;
    char subweb_buf[128], state_buf[128];
    uint32_t sid;
    parse_hands_action_args(L, 2, 3, "hands_play_action", &req, subweb_buf, state_buf);
    if (!ply) {
        lua_pushboolean(L, 0);
        return 1;
    }
    sid = sh_weap_player_spawn_id(ply);
    lua_pushboolean(L, apply_tracked_hands_action(ply, sid, &req));
    return 1;
}

static int l_hands_state(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "hands_state");
    sh_hands_state_info info;
    memset(&info, 0, sizeof info);
    info.state_id = -1;
    if (!ply || !g_we || !g_we->hands_state || !g_we->hands_state(ply, &info)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 7);
    lua_pushstring(L, sh_hands_state_name(info.state_id));
    lua_setfield(L, -2, "state");
    lua_pushinteger(L, info.state_id);
    lua_setfield(L, -2, "state_id");
    lua_pushstring(L, sh_hands_action_name(info.pending_action_id));
    lua_setfield(L, -2, "pending_action");
    lua_pushinteger(L, info.pending_action_id);
    lua_setfield(L, -2, "pending_action_id");
    if (info.weapon[0]) {
        lua_pushstring(L, info.weapon);
        lua_setfield(L, -2, "weapon");
    }
    if (info.subweb[0]) {
        lua_pushstring(L, info.subweb);
        lua_setfield(L, -2, "subweb");
    }
    if (info.node[0]) {
        lua_pushstring(L, info.node);
        lua_setfield(L, -2, "node");
    }
    return 1;
}

static int l_weapon_set_submesh(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_set_submesh");
    const char *mesh = sh_script_api_check_text(L, 2, "weapon_set_submesh", "mesh_name", 127);
    int visible, slot;
    uint32_t sid;
    if (!mesh[0]) luaL_error(L, "weapon_set_submesh needs a non-empty mesh_name");
    if (!lua_isboolean(L, 3))
        luaL_error(L, "weapon_set_submesh needs visible as a boolean, got %s", luaL_typename(L, 3));
    visible = lua_toboolean(L, 3) ? 1 : 0;
    slot = parse_hands_slot(L, 4, "weapon_set_submesh", 1);
    if (!ply) {
        lua_pushboolean(L, 0);
        return 1;
    }
    sid = sh_weap_player_spawn_id(ply);
    lua_pushboolean(L, apply_tracked_submesh(ply, sid, slot, mesh, visible));
    return 1;
}

static int l_weapon_ammo(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_ammo");
    const char *ammo_name = NULL;
    sh_weapon_ammo_info info;
    if (!lua_isnoneornil(L, 2)) {
        ammo_name = sh_script_api_check_text(L, 2, "weapon_ammo", "ammo_name", SH_SCRIPT_TEXT_ANY);
    }
    memset(&info, 0, sizeof info);
    if (!ply || !g_we || !g_we->weapon_ammo || !g_we->weapon_ammo(ply, ammo_name, &info)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, info.count);
    lua_pushinteger(L, info.max_count);
    lua_pushinteger(L, info.reserve);
    return 3;
}

static int l_weapon_magazine(lua_State *L)
{
    void *player = check_player_weap(L, 1, "weapon_magazine");
    int loaded, capacity, reserve;
    if (!player || !g_we || !g_we->weapon_magazine ||
        !g_we->weapon_magazine(player, &loaded, &capacity, &reserve)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, loaded);
    lua_pushinteger(L, capacity);
    lua_pushinteger(L, reserve);
    return 3;
}

static int l_set_weapon_ammo(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "set_weapon_ammo");
    double amount_d = sh_script_api_check_number(L, 2, "set_weapon_ammo", "amount");
    const char *ammo_name = NULL;
    if (!isfinite(amount_d) || amount_d < 0.0 || amount_d > INT_MAX)
        luaL_error(L, "set_weapon_ammo needs a non-negative engine ammo count");
    if (!lua_isnoneornil(L, 3)) {
        ammo_name = sh_script_api_check_text(L, 3, "set_weapon_ammo", "ammo_name", SH_SCRIPT_TEXT_ANY);
    }
    lua_pushboolean(L, (ply && g_we && g_we->set_weapon_ammo)
                           ? g_we->set_weapon_ammo(ply, ammo_name, (int)amount_d)
                           : 0);
    return 1;
}

static int l_swap_weapon_variant(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "swap_weapon_variant");
    int is_game = 0;
    const char *def = sh_script_check_name(L, 2, "swap_weapon_variant", 1, &is_game);
    int preserve_ammo = 1, instant = 0, give = 1, take_old = 0;
    int has_action = 0;
    sh_hands_action_req act_req;
    char act_subweb[128], act_state[128];
    sh_swap_submesh_entry meshes[SH_SWAP_MAX_SUBMESHES];
    int nmeshes = 0;
    int have_saved_ammo = 0;
    sh_weapon_ammo_info saved_ammo;
    uint32_t sid;
    int ok = 0, i;

    (void)is_game;
    memset(&act_req, 0, sizeof act_req);
    memset(&saved_ammo, 0, sizeof saved_ammo);

    /* Validate every option BEFORE touching the engine. */
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_istable(L, 3))
            luaL_error(L, "swap_weapon_variant needs opts as a table, got %s", luaL_typename(L, 3));

        lua_getfield(L, 3, "preserve_ammo");
        if (!lua_isnil(L, -1)) preserve_ammo = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);

        lua_getfield(L, 3, "instant");
        if (!lua_isnil(L, -1)) instant = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);

        lua_getfield(L, 3, "give");
        if (!lua_isnil(L, -1)) give = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);

        lua_getfield(L, 3, "take_old");
        if (!lua_isnil(L, -1)) take_old = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);

        lua_getfield(L, 3, "action");
        if (!lua_isnil(L, -1)) {
            int act_idx = lua_gettop(L);
            parse_hands_action_args(L, act_idx, act_idx + 1, "swap_weapon_variant",
                                    &act_req, act_subweb, act_state);
            has_action = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 3, "submeshes");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1))
                luaL_error(L, "swap_weapon_variant needs opts.submeshes as a table");
            lua_pushnil(L);
            while (lua_next(L, -2)) {
                if (lua_type(L, -2) == LUA_TSTRING && nmeshes < SH_SWAP_MAX_SUBMESHES) {
                    const char *mname = lua_tostring(L, -2);
                    if (mname && mname[0]) {
                        strncpy_s(meshes[nmeshes].name, sizeof meshes[0].name, mname, _TRUNCATE);
                        meshes[nmeshes].visible = lua_toboolean(L, -1) ? 1 : 0;
                        nmeshes++;
                    }
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }

    if (!ply || !g_we) {
        lua_pushboolean(L, 0);
        return 1;
    }
    {
        float cur_hp = 0.0f, max_hp = 0.0f;
        if (sh_script_api_health(ply, &cur_hp, &max_hp) && cur_hp <= 0.0f) {
            lua_pushboolean(L, 0);
            return 1;
        }
    }

    sid = sh_weap_player_spawn_id(ply);

    {
        char old_name[256] = "";
        if (g_we->active_weapon && g_we->active_weapon(ply, old_name, sizeof old_name) && old_name[0]) {
            sh_script_weapon_copy_props(sid, old_name, def);
        }
    }
    /* Suppress bringup_intro during a variant swap so it cannot override the swap action. */
    sh_script_weapon_arm_intro(ply, NULL, def, SH_INTRO_FORCE_OFF);

    if (preserve_ammo && g_we->weapon_ammo) {
        have_saved_ammo = g_we->weapon_ammo(ply, NULL, &saved_ammo);
    }

    if (g_we->swap_weapon_variant) {
        ok = g_we->swap_weapon_variant(ply, def, instant, give, take_old);
    } else if (g_we->select_weapon) {
        if (give && g_we->give_weapon) (void)g_we->give_weapon(ply, def);
        ok = g_we->select_weapon(ply, def);
    }

    if (ok) {
        int equipped_now = 0;
        if (g_we->active_weapon) {
            char cur_name[256] = "";
            if (g_we->active_weapon(ply, cur_name, sizeof cur_name) && cur_name[0] &&
                !_stricmp(cur_name, def)) {
                int pending = 0;
                if (g_we->hands_state) {
                    sh_hands_state_info hs;
                    memset(&hs, 0, sizeof hs);
                    if (g_we->hands_state(ply, &hs)) {
                        if (hs.pending_action_id == 10 || hs.pending_action_id == 11) {
                            pending = 1;
                        } else if (has_action && act_req.kind == SH_HANDS_REQ_ANIMWEB_STATE &&
                                   act_subweb[0] && hs.subweb[0] &&
                                   _stricmp(hs.subweb, act_subweb) != 0) {
                            pending = 1;
                        }
                    }
                }
                if (!pending) equipped_now = 1;
            }
        }
        cancel_pending_swap(sid);
        if (equipped_now) {
            if (preserve_ammo && have_saved_ammo && g_we->set_weapon_ammo) {
                (void)g_we->set_weapon_ammo(ply, NULL, saved_ammo.count);
                if (saved_ammo.separate_reserve || saved_ammo.reserve != saved_ammo.count) {
                    (void)g_we->set_weapon_ammo(ply, "reserve", saved_ammo.reserve);
                }
            }
            for (i = 0; i < nmeshes; i++) {
                (void)apply_tracked_submesh(ply, sid, SH_HANDS_SLOT_RIGHT, meshes[i].name, meshes[i].visible);
            }
            if (has_action) {
                (void)apply_tracked_hands_action(ply, sid, &act_req);
            }
        } else {
            int defer_ammo = 0;
            if (preserve_ammo && have_saved_ammo) {
                if (saved_ammo.count == 0) {
                    /* Defer zeroing until the swapped weapon finishes deploying so
                     * idPlayer's auto-switch-from-empty logic does not abort the
                     * raise in favor of another carried weapon that has ammo. */
                    defer_ammo = 1;
                } else if (g_we->set_weapon_ammo_for) {
                    if (!g_we->set_weapon_ammo_for(ply, def, NULL, saved_ammo.count)) {
                        defer_ammo = 1;
                    } else if (saved_ammo.separate_reserve || saved_ammo.reserve != saved_ammo.count) {
                        (void)g_we->set_weapon_ammo_for(ply, def, "reserve", saved_ammo.reserve);
                    }
                } else {
                    defer_ammo = 1;
                }
            }
            if (defer_ammo || nmeshes > 0 || has_action) {
                (void)queue_pending_swap(sid, def, defer_ammo, &saved_ammo, meshes, nmeshes,
                                         has_action, &act_req, act_subweb, act_state);
            }
        }
    }

    lua_pushboolean(L, ok);
    return 1;
}

static int l_weapon_muzzle_pos(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_muzzle_pos");
    int slot = parse_hands_slot(L, 2, "weapon_muzzle_pos", 0);
    float pos[3] = { 0, 0, 0 }, fwd[3] = { 1, 0, 0 };
    if (!ply || !g_we || !g_we->weapon_muzzle_pos || !g_we->weapon_muzzle_pos(ply, slot, pos, fwd)) {
        lua_pushnil(L);
        return 1;
    }
    sh_script_api_push_vec(L, pos);
    sh_script_api_push_vec(L, fwd);
    return 2;
}

static int l_retime_weapon_zoom(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "retime_weapon_zoom");
    lua_Integer enter_ms = luaL_checkinteger(L, 2);
    lua_Integer exit_ms = luaL_checkinteger(L, 3);
    luaL_argcheck(L, enter_ms >= 0 && enter_ms <= INT_MAX, 2, "expected nonnegative milliseconds");
    luaL_argcheck(L, exit_ms >= 0 && exit_ms <= INT_MAX, 3, "expected nonnegative milliseconds");
    lua_pushboolean(L, may_drive_hands(ply) && g_we && g_we->retime_weapon_zoom &&
                         g_we->retime_weapon_zoom(ply, (int)enter_ms, (int)exit_ms));
    return 1;
}

static int l_weapon_state(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_state");
    sh_weapon_state_info st;
    memset(&st, 0, sizeof st);
    if (!ply || !g_we || !g_we->weapon_state || !g_we->weapon_state(ply, &st)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 16);
    lua_pushstring(L, st.weapon);
    lua_setfield(L, -2, "weapon");
    lua_pushinteger(L, st.fire_mode);
    lua_setfield(L, -2, "fire_mode");
    if (st.shot_count >= 0) {
        lua_pushinteger(L, st.shot_count);
        lua_setfield(L, -2, "shot_count");
    }
    lua_pushstring(L, st.fire_mode == 1 ? "secondary" : "primary");
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, st.zoomed != 0);
    lua_setfield(L, -2, "zoomed");
    lua_pushnumber(L, (lua_Number)st.zoom_fraction);
    lua_setfield(L, -2, "zoom_fraction");
    if (st.spread >= 0.0f) {
        lua_pushnumber(L, (lua_Number)st.spread);
        lua_setfield(L, -2, "spread");
    }
    lua_pushnumber(L, (lua_Number)st.heat);
    lua_setfield(L, -2, "heat");
    lua_pushnumber(L, (lua_Number)st.heat_glow);
    lua_setfield(L, -2, "heat_glow");
    lua_pushboolean(L, st.overheat_ms > 0);
    lua_setfield(L, -2, "overheated");
    lua_pushinteger(L, st.overheat_ms);
    lua_setfield(L, -2, "overheat_ms");
    lua_pushinteger(L, st.cooling_delay_ms);
    lua_setfield(L, -2, "cooling_delay_ms");
    lua_pushnumber(L, (lua_Number)st.charge);
    lua_setfield(L, -2, "charge");
    lua_pushinteger(L, st.charge_state);
    lua_setfield(L, -2, "charge_state");
    lua_pushboolean(L, st.charge_state == 2 || st.charge_state == 3);
    lua_setfield(L, -2, "charging");
    lua_pushnumber(L, (lua_Number)st.spin_degs);
    lua_setfield(L, -2, "spin_degs");
    lua_pushnumber(L, (lua_Number)st.spin_dps);
    lua_setfield(L, -2, "spin_dps");
    return 1;
}

static void push_weap_prop_entry(lua_State *L, const sh_node_prop_entry *e)
{
    if (!e) { lua_pushnil(L); return; }
    switch (e->kind) {
    case SH_NODE_PROP_BOOL:
        lua_pushboolean(L, e->b ? 1 : 0);
        break;
    case SH_NODE_PROP_INT:
        lua_pushinteger(L, (lua_Integer)e->i);
        break;
    case SH_NODE_PROP_FLOAT:
        lua_pushnumber(L, (lua_Number)e->n);
        break;
    case SH_NODE_PROP_STRING:
        lua_pushstring(L, e->s ? e->s : "");
        break;
    case SH_NODE_PROP_VEC3: {
        float v[3] = { (float)e->v[0], (float)e->v[1], (float)e->v[2] };
        sh_script_api_push_vec(L, v);
        break;
    }
    case SH_NODE_PROP_COLOR:
        lua_createtable(L, 0, 4);
        lua_pushnumber(L, (lua_Number)e->v[0]); lua_setfield(L, -2, "r");
        lua_pushnumber(L, (lua_Number)e->v[1]); lua_setfield(L, -2, "g");
        lua_pushnumber(L, (lua_Number)e->v[2]); lua_setfield(L, -2, "b");
        lua_pushnumber(L, (lua_Number)e->v[3]); lua_setfield(L, -2, "a");
        break;
    default:
        lua_pushnil(L);
        break;
    }
}

static int resolve_target_weapon_for_props(lua_State *L, void *ply, int opt_arg, const char *call,
                                           char *out, size_t cap)
{
    out[0] = 0;
    if (lua_gettop(L) >= opt_arg && !lua_isnil(L, opt_arg)) {
        int is_game = 0;
        const char *name = sh_script_check_name(L, opt_arg, call, 1, &is_game);
        if (!name || !name[0]) return 0;
        strncpy_s(out, cap, name, _TRUNCATE);
        return 1;
    }
    if (g_we && g_we->active_weapon && g_we->active_weapon(ply, out, cap) && out[0]) {
        return 1;
    }
    return 0;
}

static int l_weapon_prop(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_prop");
    const char *key = luaL_checkstring(L, 2);
    char wdecl[256];
    uint32_t sid;
    const sh_node_prop_bag *bag;
    size_t i;

    if (!ply || !key || !key[0]) { lua_pushnil(L); return 1; }
    if (!resolve_target_weapon_for_props(L, ply, 3, "weapon_prop", wdecl, sizeof wdecl)) {
        lua_pushnil(L);
        return 1;
    }
    sid = sh_weap_player_spawn_id(ply);
    bag = sh_script_weapon_get_props(sid, wdecl);
    if (!bag) { lua_pushnil(L); return 1; }
    for (i = 0; i < bag->count; i++) {
        if (!_stricmp(bag->items[i].name, key)) {
            push_weap_prop_entry(L, &bag->items[i]);
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

static int l_weapon_props(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_props");
    char wdecl[256];
    uint32_t sid;
    const sh_node_prop_bag *bag;
    size_t i;

    if (!ply || !resolve_target_weapon_for_props(L, ply, 2, "weapon_props", wdecl, sizeof wdecl)) {
        lua_newtable(L);
        return 1;
    }
    lua_newtable(L);
    sid = sh_weap_player_spawn_id(ply);
    bag = sh_script_weapon_get_props(sid, wdecl);
    if (!bag) return 1;
    for (i = 0; i < bag->count; i++) {
        push_weap_prop_entry(L, &bag->items[i]);
        lua_setfield(L, -2, bag->items[i].name);
    }
    return 1;
}

static int l_weapon_spin_impulse(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_spin_impulse");
    float dps = (float)luaL_checknumber(L, 2);
    float target_delta = (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) ? (float)luaL_checknumber(L, 3) : 0.0f;
    int ok = 0;
    if (may_drive_hands(ply) && g_we && g_we->weapon_spin_impulse && isfinite(dps) && isfinite(target_delta)) {
        ok = g_we->weapon_spin_impulse(ply, dps, target_delta);
    }
    lua_pushboolean(L, ok);
    return 1;
}

static int l_weapon_set_render_parm(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_set_render_parm");
    const char *parm = sh_script_api_check_text(L, 2, "weapon_set_render_parm", "a renderParm name", SH_SCRIPT_TEXT_ANY);
    float v[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    int slot = SH_HANDS_SLOT_RIGHT;
    int ok = 0;

    if (lua_istable(L, 3)) {
        const char *k1[4] = { "x", "y", "z", "w" };
        const char *k2[4] = { "r", "g", "b", "a" };
        int i;
        for (i = 0; i < 4; i++) {
            lua_getfield(L, 3, k1[i]);
            if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_getfield(L, 3, k2[i]); }
            if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, 3, i + 1); }
            if (lua_isnumber(L, -1)) v[i] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
    } else {
        v[0] = v[1] = v[2] = (float)sh_script_api_check_number(L, 3, "weapon_set_render_parm", "value");
    }
    if (!lua_isnoneornil(L, 4)) {
        luaL_checktype(L, 4, LUA_TTABLE);
        lua_getfield(L, 4, "slot");
        slot = parse_hands_slot(L, -1, "weapon_set_render_parm", 1);
        lua_pop(L, 1);
    }
    for (int i = 0; i < 4; ++i)
        if (!isfinite(v[i])) return sh_script_refuse(L, "weapon_set_render_parm needs finite components");

    if (local_weapon_view(ply) && parm && parm[0] && g_we && g_we->weapon_set_render_parm) {
        ok = g_we->weapon_set_render_parm(ply, slot, parm, v);
    }
    lua_pushboolean(L, ok);
    return 1;
}

/* =================================================== weapon hook glue */

static int push_fire(lua_State *L, void *raw)
{
    sh_weap_hook_ctx *c = (sh_weap_hook_ctx *)raw;
    const char *wname = c->wep1 ? c->wep1 : "";
    int fm = (c->fire_mode == 1) ? 1 : 0;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, wname);
    lua_createtable(L, 0, 3);
    lua_pushstring(L, wname);
    lua_setfield(L, -2, "weapon");
    lua_pushstring(L, fm == 1 ? "secondary" : "primary");
    lua_setfield(L, -2, "mode");
    lua_pushinteger(L, fm);
    lua_setfield(L, -2, "fire_mode");
    return 3;
}

static int consume_fire(lua_State *L, int base, int nret, void *raw)
{
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        ((sh_weap_hook_ctx *)raw)->suppress = 1;
        return 1;
    }
    return 0;
}

int sh_script_weapon_is_hologram_fp(const void *fp)
{
    if (!fp) return 0;
    return ((*(const uint8_t *)((const uint8_t *)fp + SH_FIREPARMS_HOLOGRAM_OFF) & 1u) != 0) ? 1 : 0;
}

int sh_script_weapon_fire_mode_of(const void *weapon)
{
    int fm;
    if (!weapon) return 0;
    fm = *(const int *)((const uint8_t *)weapon + SH_WEAPON_INIT_FIRE_MODE_OFF);
    if (fm == -1) fm = *(const int *)((const uint8_t *)weapon + SH_WEAPON_FIRE_MODE_OFF);
    return (fm == 1) ? 1 : 0;
}

int sh_script_weapon_fire_check_ex(uint64_t ply_h, const char *weapon_decl, int fire_mode, int is_hologram)
{
    sh_weap_hook_ctx ctx;
    if (is_hologram) return 1;
    if (!ply_h || !weapon_decl || !weapon_decl[0]) return 1;
    if (!sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_FIRE)) return 1;
    ctx.ply_h = (sh_script_handle)ply_h;
    ctx.wep1 = weapon_decl;
    ctx.wep2 = NULL;
    ctx.fire_mode = (fire_mode == 1) ? 1 : 0;
    ctx.suppress = 0;
    if (sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_FIRE, push_fire, consume_fire, &ctx) && ctx.suppress)
        return 0;
    return 1;
}

int sh_script_weapon_fire_check(uint64_t ply_h, const char *weapon_decl)
{
    return sh_script_weapon_fire_check_ex(ply_h, weapon_decl, 0, 0);
}

/* Inventory identity and controls. No Lua key contains a native address. */

static sh_weapon_objects g_objects;
void sh_weapon_objects_bind(const sh_weapon_objects *engine)
{
    if (engine) g_objects = *engine;
    else memset(&g_objects, 0, sizeof g_objects);
}

enum {
    ITEM_DECL = 0x30, ITEM_QUICK_SLOT = 0x40, WEAPON_CHARGE = 0x1768,
    PLAYER_STATUS = 0x28a20, STATUS_ACTIVE = 0x20, STATUS_DECL = 0x398,
    STATUS_SLOTS = 10, WEAPON_UPGRADES = 0x1870
};

typedef struct carried_ref {
    sh_script_handle owner;
    int kind;
    void *ptr, *decl;
    uint32_t generation;
    void *applied;
    int mod_changed, object_number;
} carried_ref;

static carried_ref *g_carried;
static size_t g_carried_count;

static void carried_reset(void)
{
    free(g_carried);
    g_carried = NULL;
    g_carried_count = 0;
}

static void *object_ptr(const void *p, unsigned off)
{
    return *(void *const *)((const uint8_t *)p + off);
}

static int object_int(const void *p, unsigned off)
{
    return *(const int *)((const uint8_t *)p + off);
}

static void *object_decl(void *p, int kind)
{
    if (kind == SH_API_KIND_HANDS || !p) return NULL;
    return object_ptr(p, kind == SH_API_KIND_STATUS_EFFECT ? STATUS_DECL : ITEM_DECL);
}

/* The component on this build is embedded only in idPlayer. Its static
 * list contains vacant slots. Do not mistake the count for a dense prefix. */
static void *status_component(void *actor)
{
    return actor && sh_script_api_kind(actor) == SH_SCRIPT_KIND_PLAYER ?
        (uint8_t *)actor + PLAYER_STATUS : NULL;
}

static void *object_list(void *owner, int kind, int *count)
{
    void *list;
    int n;
    *count = 0;
    if (!owner || sh_script_api_kind(owner) != SH_SCRIPT_KIND_PLAYER) return NULL;
    if (kind == SH_API_KIND_STATUS_EFFECT) {
        list = (uint8_t *)owner + PLAYER_STATUS + STATUS_ACTIVE;
    } else {
        if (!g_objects.inventory || !g_objects.item) return NULL;
        list = g_objects.inventory(owner);
    }
    if (!list || !object_ptr(list, 0)) return NULL;
    n = object_int(list, 8);
    if (n < 0 || (kind == SH_API_KIND_STATUS_EFFECT && n > STATUS_SLOTS)) return NULL;
    *count = n;
    return list;
}

static void *member_at(void *list, int kind, int index)
{
    if (kind != SH_API_KIND_STATUS_EFFECT) return g_objects.item(list, index);
    uint8_t *fx = ((void **)object_ptr(list, 0))[index];
    /* RemoveEffect sets inActive before the component reclaims its slot. */
    return fx && !fx[0x3a0] ? fx : NULL;
}

static const char *carried_class(void *p)
{
#ifdef SH_SCRIPT_PURE
    const sh_script_engine *e = sh_script_api_engine();
    return e && e->class_name ? e->class_name(p) : NULL;
#else
    /* idEventReceiver is not an idEntity. The entityDef offset is invalid
     * here, but the primary vtable names the concrete class on both builds. */
    return p ? sh_rtti_class_of(*(const void *const *const *)p) : NULL;
#endif
}

static int is_weapon_item(void *p)
{
#ifdef SH_SCRIPT_PURE
    const sh_script_engine *e = sh_script_api_engine();
    return p && e && e->is_class && e->is_class(p, "idWeapon") == 1;
#else
    const char *cls = carried_class(p);
    return cls && (!strcmp(cls, "idWeapon") || sh_rtti_is_a(cls, "idWeapon"));
#endif
}

static int member_live(void *owner, void *ptr, int kind)
{
    int n;
    void *list;
    if (!owner || !ptr) return 0;
    if (kind == SH_API_KIND_HANDS)
        return sh_script_api_kind(owner) == SH_SCRIPT_KIND_PLAYER && ptr == (uint8_t *)owner + SH_PLAYER_HANDS_OFF;
    list = object_list(owner, kind, &n);
    for (int i = 0; i < n; ++i)
        if (member_at(list, kind, i) == ptr) return 1;
    return 0;
}

static carried_ref *carried_key(uint64_t key)
{
    uint32_t index = (uint32_t)key;
    if (!index || index > g_carried_count) return NULL;
    carried_ref *r = &g_carried[index - 1];
    return r->ptr && r->generation == (uint32_t)(key >> 32) ? r : NULL;
}

static void *carried_object(int kind, uint64_t key, const char **cls)
{
    carried_ref *r = carried_key(key);
    if (!r || r->kind != kind) return NULL;
    /* Do not try to inspect a saved pointer before finding it in a live list. */
    if (!member_live(sh_script_handle_entity(r->owner), r->ptr, kind) ||
        object_int(r->ptr, 8) != r->object_number || object_decl(r->ptr, kind) != r->decl ||
        (kind == SH_API_KIND_WEAPON && !is_weapon_item(r->ptr))) {
        r->ptr = NULL;
        return NULL;
    }
    if (cls) {
        const char *name = carried_class(r->ptr);
        if (name && *name) *cls = name;
    }
    return r->ptr;
}

static const sh_script_handle_ops carried_ops = { carried_object };

static uint64_t carried_id(void *owner, void *object, int kind)
{
    sh_script_handle h = sh_script_api_handle_of(owner);
    void *decl = object_decl(object, kind);
    size_t free_index = g_carried_count;
    if (!h || !object) return 0;
    for (size_t i = 0; i < g_carried_count; ++i) {
        carried_ref *r = g_carried + i;
        if (r->ptr == object && r->owner == h && r->kind == kind && r->decl == decl &&
            r->object_number == object_int(object, 8))
            return ((uint64_t)r->generation << 32) | (i + 1);
        if (!r->ptr || r->ptr == object) free_index = i;
    }
    if (free_index == g_carried_count) {
        carried_ref *next = realloc(g_carried, (g_carried_count + 1) * sizeof *next);
        if (!next) return 0;
        g_carried = next;
        memset(&next[g_carried_count++], 0, sizeof *next);
    }
    carried_ref *r = &g_carried[free_index];
    ++r->generation;
    r->owner = h;
    r->kind = kind;
    r->ptr = object;
    r->decl = decl;
    r->object_number = object_int(object, 8);
    r->applied = NULL;
    r->mod_changed = 0;
    return ((uint64_t)r->generation << 32) | (free_index + 1);
}

static void push_member(lua_State *L, void *player, void *object, int kind)
{
    if (kind == SH_API_KIND_ITEM && is_weapon_item(object)) kind = SH_API_KIND_WEAPON;
    uint64_t id = carried_id(player, object, kind);
    if (id) sh_script_push_handle(L, kind, id);
    else lua_pushnil(L);
}

void sh_weapon_push_object(lua_State *L, void *player, void *object, int kind)
{
    if (member_live(player, object, kind)) push_member(L, player, object, kind);
    else lua_pushnil(L);
}

static int list_members(lua_State *L, int kind)
{
    int n, out = 0;
    void *p = sh_script_api_entity(L, 1, kind == SH_API_KIND_ITEM ? "items" : "status_effects", NULL);
    void *list = object_list(p, kind, &n);
    if (!p) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; ++i) {
        void *o = member_at(list, kind, i);
        if (!o) continue;
        push_member(L, p, o, kind);
        lua_rawseti(L, -2, ++out);
    }
    return 1;
}

static int l_items(lua_State *L) { return list_members(L, SH_API_KIND_ITEM); }
static int l_status_effects(lua_State *L) { return list_members(L, SH_API_KIND_STATUS_EFFECT); }

static int l_hands(lua_State *L)
{
    void *p = check_player_weap(L, 1, "hands");
    if (!p) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    push_member(L, p, (uint8_t *)p + SH_PLAYER_HANDS_OFF, SH_API_KIND_HANDS);
    return 1;
}

static int find_member(lua_State *L, int weapon)
{
    const char *call = weapon ? "weapon" : "item";
    void *p = check_player_weap(L, 1, call);
    int slot = weapon && lua_isinteger(L, 2), n;
    const char *name = slot || (weapon && lua_isnoneornil(L, 2)) ? NULL : sh_script_check_name(L, 2, call, 1, NULL);
    void *list = object_list(p, SH_API_KIND_ITEM, &n);
    void *active = !slot && !name && p && g_objects.equipped ? g_objects.equipped(p) : NULL;
    for (int i = 0; i < n; ++i) {
        void *o = member_at(list, SH_API_KIND_ITEM, i);
        if (!o || (weapon && !is_weapon_item(o))) continue;
        if (slot) {
            if (lua_tointeger(L, 2) != object_int(o, ITEM_QUICK_SLOT)) continue;
        } else if (name) {
            void *decl = object_ptr(o, ITEM_DECL);
            const char *actual = decl && g_objects.name ? g_objects.name(decl) : NULL;
            if (!actual || _stricmp(name, actual)) continue;
        } else if (active != o) continue;
        push_member(L, p, o, SH_API_KIND_ITEM);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int l_item(lua_State *L) { return find_member(L, 0); }
static int l_weapon(lua_State *L) { return find_member(L, 1); }

static int carried_owner(lua_State *L)
{
    uint64_t key;
    int kind;
    if (sh_script_handle_at(L, 1, &kind, &key) == 2 && carried_object(kind, key, NULL))
        sh_script_push_entity(L, carried_key(key)->owner);
    else lua_pushnil(L);
    return 1;
}

static int carried_decl(lua_State *L)
{
    uint64_t key;
    int kind;
    const char *name = NULL;
    if (sh_script_handle_at(L, 1, &kind, &key) == 2 && carried_object(kind, key, NULL)) {
        void *decl = carried_key(key)->decl;
        if (decl && g_objects.name) name = g_objects.name(decl);
    }
    lua_pushstring(L, name);
    return 1;
}

static int option_flag(lua_State *L, int pos, const char *name, int def)
{
    if (!lua_isnoneornil(L, pos)) {
        luaL_checktype(L, pos, LUA_TTABLE);
        lua_getfield(L, pos, name);
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1)) sh_script_refuse(L, "opts.%s needs true or false", name);
            def = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);
    }
    return def;
}

static int l_add_status_effect(lua_State *L)
{
    void *p = sh_script_api_entity(L, 1, "add_status_effect", NULL);
    void *c = status_component(p);
    const char *name = sh_script_check_name(L, 2, "add_status_effect", 1, NULL);
    const sh_script_engine *e = sh_script_api_engine();
    void *decl = c && e && e->decl ? e->decl("statusEffect", name) : NULL;
    int apply = option_flag(L, 3, "apply", 1), refresh = option_flag(L, 3, "refresh", 0);
    lua_Integer slot = -1;
    if (!lua_isnoneornil(L, 3)) {
        lua_getfield(L, 3, "slot");
        slot = luaL_optinteger(L, -1, -1);
        lua_pop(L, 1);
    }
    if (slot < -1 || slot >= STATUS_SLOTS || (refresh && (slot != -1 || !apply)))
        return sh_script_refuse(L, "add_status_effect needs a slot from -1 to 9 or refresh with automatic placement and apply");
    int n;
    void *list = object_list(p, SH_API_KIND_STATUS_EFFECT, &n);
    if (!decl || !list || !g_objects.add || !g_objects.refresh) goto missing;
    if (refresh) {
        g_objects.refresh(c, decl);
    } else {
        if (slot >= n || (slot >= 0 && member_at(list, SH_API_KIND_STATUS_EFFECT, (int)slot))) goto missing;
        slot = g_objects.add(c, decl, (int)slot, (unsigned char)apply);
        if (slot < 0) goto missing;
    }
    list = object_list(p, SH_API_KIND_STATUS_EFFECT, &n);
    for (int i = 0; i < n; ++i) {
        void *fx = member_at(list, SH_API_KIND_STATUS_EFFECT, i);
        if (fx && (slot == -1 || i == slot) && object_ptr(fx, STATUS_DECL) == decl) {
            push_member(L, p, fx, SH_API_KIND_STATUS_EFFECT);
            return 1;
        }
    }
missing:
    lua_pushnil(L);
    return 1;
}

static int l_status_remove(lua_State *L)
{
    typedef void (*remove_fn)(void *);
    void *fx = sh_script_check_handle(L, 1, SH_API_KIND_STATUS_EFFECT, "remove", NULL);
    if (fx) {
        /* A remove handler may itself request removal of this effect. */
        static void *removing;
        if (fx == removing) return sh_script_gone(L, SH_SCRIPT_GONE_ACTION);
        void *outer = removing;
        removing = fx;
        ((remove_fn)(*(void ***)fx)[13])(fx);
        removing = outer;
    }
    lua_pushboolean(L, fx != NULL);
    return 1;
}

static int l_burn(lua_State *L)
{
    void *actor = sh_script_api_entity(L, 1, "burn", NULL), *source = NULL;
    float intensity, rate;
    if (!actor || !g_objects.burning || !g_objects.burning(actor, &intensity, &rate, &source))
        return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, intensity); lua_setfield(L, -2, "intensity");
    lua_pushnumber(L, rate); lua_setfield(L, -2, "rate");
    sh_script_api_push_engine_entity(L, source); lua_setfield(L, -2, "attacker");
    return 1;
}

static int l_is_burning(lua_State *L)
{
    void *actor = sh_script_api_entity(L, 1, "is_burning", NULL);
    if (!actor) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    lua_pushboolean(L, g_objects.burning && g_objects.burning(actor, NULL, NULL, NULL));
    return 1;
}


/* Controls accept either a chosen inventory weapon or the player's active one. */
static void *control_weapon(lua_State *L, const char *call, uint64_t *id)
{
    int kind;
    uint64_t key;
    if (sh_script_handle_at(L, 1, &kind, &key) == 2)
        return sh_script_check_handle(L, 1, SH_API_KIND_WEAPON, call, id);
    void *p = check_player_weap(L, 1, call);
    void *w = p && g_objects.equipped ? g_objects.equipped(p) : NULL;
    if (!member_live(p, w, SH_API_KIND_WEAPON) || !is_weapon_item(w)) return NULL;
    if (id) *id = carried_id(p, w, SH_API_KIND_WEAPON);
    return w;
}

static int checked_mode(lua_State *L)
{
    lua_Integer m = luaL_checkinteger(L, 2);
    if (m != 0 && m != 1) return sh_script_refuse(L, "fire mode must be 0 or 1");
    return (int)m;
}

static int l_weapon_fire_mode(lua_State *L)
{
    void *w = control_weapon(L, "weapon_fire_mode", NULL);
    if (w) lua_pushinteger(L, object_int(w, SH_WEAPON_FIRE_MODE_OFF));
    else lua_pushnil(L);
    return 1;
}

static int l_set_weapon_fire_mode(lua_State *L)
{
    int m = checked_mode(L), force = option_flag(L, 3, "force", 0);
    void *w = control_weapon(L, "set_weapon_fire_mode", NULL);
    lua_pushboolean(L, w && g_objects.set_mode && g_objects.set_mode(w, m, (unsigned char)force));
    return 1;
}

static int l_weapon_charge(lua_State *L)
{
    void *w = control_weapon(L, "weapon_charge", NULL);
    if (w) lua_pushnumber(L, *(float *)((uint8_t *)w + WEAPON_CHARGE));
    else lua_pushnil(L);
    return 1;
}

static int l_set_weapon_charge(lua_State *L)
{
    double f = sh_script_api_check_number(L, 2, "set_weapon_charge", "charge fraction");
    if (!(f >= 0 && f <= 1)) return sh_script_refuse(L, "weapon charge must be between 0 and 1");
    void *w = control_weapon(L, "set_weapon_charge", NULL);
    if (w && g_objects.full && g_objects.charge) {
        if (f == 1) g_objects.full(w);
        else g_objects.charge(w, (float)f);
        lua_pushboolean(L, 1);
    } else lua_pushboolean(L, 0);
    return 1;
}

static int l_discharge_weapon_charge(lua_State *L)
{
    int force = option_flag(L, 2, "force", 0);
    void *w = control_weapon(L, "discharge_weapon_charge", NULL);
    if (w && g_objects.discharge) g_objects.discharge(w, (unsigned char)force);
    lua_pushboolean(L, w && g_objects.discharge);
    return 1;
}

static int l_weapon_can_fire(lua_State *L)
{
    typedef unsigned char (*can_mode)(void *, int);
    typedef unsigned char (*can_current)(void *);
    int mode = lua_isnoneornil(L, 2) ? -1 : checked_mode(L);
    void *w = control_weapon(L, "weapon_can_fire", NULL);
    if (!w) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    void **vt = *(void ***)w;
    lua_pushboolean(L, mode == -1 ? ((can_current)vt[140])(w) : ((can_mode)vt[139])(w, mode));
    return 1;
}

static void *weapon_upgrade(carried_ref *r)
{
    if (r->mod_changed) return r->applied;
    const uint8_t *list = (uint8_t *)r->ptr + WEAPON_UPGRADES;
    uint8_t *row = object_ptr(list, 0);
    int n = object_int(list, 8);
    for (int i = 0; row && i < n; ++i, row += 16)
        if (object_int(row, 8) > 0 && object_ptr(row, 0)) return object_ptr(row, 0);
    return NULL;
}

static int l_weapon_mod(lua_State *L)
{
    uint64_t key;
    void *w = control_weapon(L, "weapon_mod", &key);
    carried_ref *r = w ? carried_key(key) : NULL;
    void *mod = r ? weapon_upgrade(r) : NULL;
    lua_pushstring(L, mod && g_objects.name ? g_objects.name(mod) : NULL);
    return 1;
}

static int l_set_weapon_mod(lua_State *L)
{
    typedef void (*change_fn)(void *, void *, void *);
    const char *name = lua_isnoneornil(L, 2) ? NULL : sh_script_check_name(L, 2, "set_weapon_mod", 1, NULL);
    const sh_script_engine *e = sh_script_api_engine();
    void *mod = name && e && e->decl ? e->decl("upgrade", name) : NULL;
    uint64_t key;
    void *w = control_weapon(L, "set_weapon_mod", &key);
    carried_ref *r = w ? carried_key(key) : NULL;
    if (!r || (name && !mod)) return sh_script_gone(L, SH_SCRIPT_GONE_ACTION);
    void *old = weapon_upgrade(r);
    void *p = sh_script_handle_entity(r->owner);
    if (!p) return sh_script_gone(L, SH_SCRIPT_GONE_ACTION);
    if (old != mod) {
        if (old) ((change_fn)(*(void ***)w)[83])(w, p, old);
        if (!carried_object(SH_API_KIND_WEAPON, key, NULL)) return sh_script_gone(L, SH_SCRIPT_GONE_ACTION);
        if (mod) ((change_fn)(*(void ***)w)[82])(w, p, mod);
        r = carried_key(key);
        if (r) { r->applied = mod; r->mod_changed = 1; }
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_first_person_weapon_tracers(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "first_person_weapon_tracers", 0, NULL);
    lua_pushboolean(L, !sh_weapon_hides_tracers(name));
    return 1;
}

static int l_weapon_spread_response(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "weapon_spread_response", 0, NULL);
    float range, rate, threshold;
    int ticks;
    if (!sh_weapon_spread_profile(name, &range, &ticks, &rate, &threshold)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, range); lua_setfield(L, -2, "crouch_range");
    lua_pushinteger(L, ticks); lua_setfield(L, -2, "crouch_recovery_ticks");
    lua_pushnumber(L, rate); lua_setfield(L, -2, "movement_rate");
    lua_pushnumber(L, threshold); lua_setfield(L, -2, "movement_threshold");
    return 1;
}

static int l_item_owner(lua_State *L) { return carried_owner(L); }
static int l_item_decl(lua_State *L) { return carried_decl(L); }
static int l_hands_owner(lua_State *L) { return carried_owner(L); }
static int l_status_effect_owner(lua_State *L) { return carried_owner(L); }
static int l_status_effect_decl(lua_State *L) { return carried_decl(L); }
static int l_weapon_weapon_fire_mode(lua_State *L) { return l_weapon_fire_mode(L); }
static int l_weapon_set_weapon_fire_mode(lua_State *L) { return l_set_weapon_fire_mode(L); }
static int l_weapon_weapon_charge(lua_State *L) { return l_weapon_charge(L); }
static int l_weapon_set_weapon_charge(lua_State *L) { return l_set_weapon_charge(L); }
static int l_weapon_discharge_weapon_charge(lua_State *L) { return l_discharge_weapon_charge(L); }
static int l_weapon_weapon_mod(lua_State *L) { return l_weapon_mod(L); }
static int l_weapon_set_weapon_mod(lua_State *L) { return l_set_weapon_mod(L); }
static int l_weapon_weapon_can_fire(lua_State *L) { return l_weapon_can_fire(L); }

#include "../render/script_api_combat.h"
#include "weapon_shot.inc"

typedef struct damage_frame {
    void *parms;
    const uint8_t *trace;
    uint64_t id;
} damage_frame;

static damage_frame g_damage_views[16];
static unsigned g_damage_depth;
static uint32_t g_damage_serial;

uint64_t sh_weapon_damage_begin(void *parms, const void *trace)
{
    if (!parms || g_damage_depth >= sizeof g_damage_views / sizeof *g_damage_views) return 0;
    damage_frame *d = &g_damage_views[g_damage_depth++];
    d->parms = parms;
    d->trace = trace;
    d->id = ((uint64_t)++g_damage_serial << 8) | g_damage_depth;
    return d->id;
}

static damage_frame *damage_lookup(uint64_t key)
{
    unsigned i = (unsigned)(key & 255);
    if (!i || i > g_damage_depth || g_damage_views[i - 1].id != key) return NULL;
    return &g_damage_views[i - 1];
}

void sh_weapon_damage_end(uint64_t key)
{
    if (g_damage_depth && g_damage_views[g_damage_depth - 1].id == key) {
        --g_damage_depth;
        memset(g_damage_views + g_damage_depth, 0, sizeof *g_damage_views);
    }
}

static void *damage_object(int kind, uint64_t key, const char **name)
{
    damage_frame *d = damage_lookup(key);
    (void)kind;
    if (name) *name = "idDamageParms";
    return d ? d->parms : NULL;
}
static const sh_script_handle_ops damage_ops = { damage_object };

static int l_damage_location(lua_State *L)
{
    int kind;
    uint64_t key;
    damage_frame *d = sh_script_handle_at(L, 1, &kind, &key) == 2 && kind == SH_API_KIND_DAMAGE_VIEW
                    ? damage_lookup(key) : NULL;
    if (d && d->trace) lua_pushinteger(L, *(const int *)(d->trace + SH_COMBAT_TRACE_BODY_ID));
    else lua_pushnil(L);
    return 1;
}

void sh_weapon_damage_fields(lua_State *L, uint64_t key)
{
    damage_frame *d = damage_lookup(key);
    if (!d) return;
    sh_script_push_handle(L, SH_API_KIND_DAMAGE_VIEW, key);
    lua_setfield(L, -2, "parms");
    if (!d->trace) return;
    lua_pushinteger(L, *(const int *)(d->trace + SH_COMBAT_TRACE_BODY_ID));
    lua_setfield(L, -2, "location");
    lua_pushinteger(L, *(const unsigned *)(d->trace + SH_COMBAT_TRACE_SURF_FLAGS));
    lua_setfield(L, -2, "surface_flags");
    sh_script_api_push_vec(L, (const float *)(d->trace + SH_COMBAT_TRACE_POINT));
    lua_setfield(L, -2, "point");
    sh_script_api_push_vec(L, (const float *)(d->trace + SH_COMBAT_TRACE_NORMAL));
    lua_setfield(L, -2, "normal");
}

#include "script_api_weapon.gen.h"

void sh_script_weapon_register(void)
{
    if (g_weap_registered) return;
    g_weap_registered = 1;
    sh_script_handle_kind_ops(SH_API_KIND_DAMAGE_VIEW, &damage_ops);
    sh_script_handle_kind_ops(SH_API_KIND_ITEM, &carried_ops);
    sh_script_handle_kind_ops(SH_API_KIND_HANDS, &carried_ops);
    sh_script_handle_kind_ops(SH_API_KIND_STATUS_EFFECT, &carried_ops);
    sh_script_api_add_rows(k_api_weapon, K_API_WEAPON_COUNT);
    sh_script_api_add_closer(sh_script_weapon_reset);
    sh_script_api_add_mod_closer(sh_weapon_clear_tracer_visibility);
    sh_script_api_add_mod_closer(sh_weap_clear_spread_responses);
    sh_script_api_add_ticker(sh_script_weapon_tick);
}
