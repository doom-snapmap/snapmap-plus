/* script_api_weapon.c -- Scripted Weapon (SWEP) hooks, 1P idHands action/anim
 * hooks, ammo reflection, named submesh show/hide, muzzle pose, and weapon
 * variant/mod swap. Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_weapon.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../hook.h"
#include "script_api_reflect.h"
#include "script_node.h"
#endif

static const sh_script_weapon_engine *g_we;
static int g_weap_registered;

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

static void weap_prop_bag_free_local(sh_node_prop_bag *bag)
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

static int weap_prop_bag_copy_local(sh_node_prop_bag *dst, const sh_node_prop_bag *src)
{
    size_t i;
    if (!dst) return 0;
    weap_prop_bag_free_local(dst);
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
                weap_prop_bag_free_local(dst);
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
    weap_prop_bag_free_local(&g_weapon_props[idx].bag);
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
    if (!weap_prop_bag_copy_local(&g_weapon_props[idx].bag, bag)) {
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
    if (weap_prop_bag_copy_local(&tmp, src)) {
        sh_script_weapon_set_props(spawn_id, to_decl, &tmp);
    }
    weap_prop_bag_free_local(&tmp);
}

void sh_script_weapon_clear_props(void)
{
    int i;
    for (i = 0; i < SH_WEAP_MAX_PROP_SLOTS; i++) {
        weap_prop_bag_free_local(&g_weapon_props[i].bag);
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

static int apply_tracked_submesh(void *ply, uint32_t sid, int slot, const char *mesh_name, int visible);
static int apply_tracked_hands_action(void *ply, uint32_t sid, const sh_hands_action_req *req);

#ifndef SH_SCRIPT_PURE
static void *player_equipped_weapon(void *player);
#endif

static uint32_t player_spawn_id(void *ply)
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
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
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

static void queue_pending_idle_return(uint32_t spawn_id, const char *subweb, const char *state)
{
    int i, idx = -1;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || !state || !state[0] || !_stricmp(state, "idle")) return;
    for (i = 0; i < SH_WEAP_MAX_PENDING_TAKES; i++) {
        if (g_pending_idle_returns[i].in_use && g_pending_idle_returns[i].spawn_id == spawn_id) {
            idx = i;
            break;
        }
        if (!g_pending_idle_returns[i].in_use && idx < 0) idx = i;
    }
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
        if (!ply || sh_script_api_kind(ply) != SH_SCRIPT_KIND_PLAYER) {
            pt->in_use = 0;
            continue;
        }
        pt->ticks++;
#ifndef SH_SCRIPT_PURE
        if (pt->old_wep) {
            void *cur = player_equipped_weapon(ply);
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
        if (!ply || sh_script_api_kind(ply) != SH_SCRIPT_KIND_PLAYER) {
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
                if (ps->saved_ammo.reserve != ps->saved_ammo.count) {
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
        if (!ply || sh_script_api_kind(ply) != SH_SCRIPT_KIND_PLAYER) {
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
    if (!ply || !g_we || !g_we->weapon_set_submesh || !mesh_name || !mesh_name[0]) return 0;
    if (!g_we->weapon_set_submesh(ply, slot, mesh_name, visible ? 1 : 0, &prev)) return 0;
    track_submesh_override(sid, slot, mesh_name, prev);
    return 1;
}

static int apply_tracked_hands_action(void *ply, uint32_t sid, const sh_hands_action_req *req)
{
    if (!ply || !g_we || !req) return 0;
    if (req->kind == SH_HANDS_REQ_CLEAR) {
        if (g_we->hands_clear_action) return g_we->hands_clear_action(ply);
        if (g_we->hands_play_action)  return g_we->hands_play_action(ply, req);
        return 0;
    }
    if (!g_we->hands_play_action) return 0;
    if (!g_we->hands_play_action(ply, req)) return 0;
    track_hands_dirty(sid);
    if (req->kind == SH_HANDS_REQ_ANIMWEB_STATE && req->state && req->state[0] &&
        _stricmp(req->state, "idle") != 0) {
        queue_pending_idle_return(sid, req->subweb, req->state);
    }
    return 1;
}

void sh_script_weapon_reset(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    int i;
    if (e && e->resolve && g_we) {
        if (g_we->weapon_set_submesh) {
            for (i = g_submesh_override_count - 1; i >= 0; i--) {
                void *ply = e->resolve(g_submesh_overrides[i].spawn_id);
                if (ply && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER) {
                    (void)g_we->weapon_set_submesh(ply, g_submesh_overrides[i].slot,
                                                   g_submesh_overrides[i].mesh_name,
                                                   g_submesh_overrides[i].orig_visible, NULL);
                }
            }
        }
        if (g_we->hands_clear_action) {
            for (i = 0; i < g_hands_dirty_count; i++) {
                void *ply = e->resolve(g_hands_dirty_sids[i]);
                if (ply && sh_script_api_kind(ply) == SH_SCRIPT_KIND_PLAYER) {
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
            if (v < 0.0 || v > 1000000.0)
                luaL_error(L, "give_weapon needs opts.ammo between 0 and 1000000");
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
    sid = player_spawn_id(ply);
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
    sid = player_spawn_id(ply);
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

static int l_set_weapon_ammo(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "set_weapon_ammo");
    double amount_d = sh_script_api_check_number(L, 2, "set_weapon_ammo", "amount");
    const char *ammo_name = NULL;
    if (amount_d < 0.0 || amount_d > 1000000.0)
        luaL_error(L, "set_weapon_ammo needs amount between 0 and 1000000");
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

    sid = player_spawn_id(ply);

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
                if (saved_ammo.reserve != saved_ammo.count) {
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
                    } else if (saved_ammo.reserve != saved_ammo.count) {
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

static int l_weapon_state(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "weapon_state");
    sh_weapon_state_info st;
    memset(&st, 0, sizeof st);
    if (!ply || !g_we || !g_we->weapon_state || !g_we->weapon_state(ply, &st)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 15);
    lua_pushstring(L, st.weapon);
    lua_setfield(L, -2, "weapon");
    lua_pushinteger(L, st.fire_mode);
    lua_setfield(L, -2, "fire_mode");
    lua_pushstring(L, st.fire_mode == 1 ? "secondary" : "primary");
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, st.zoomed != 0);
    lua_setfield(L, -2, "zoomed");
    lua_pushnumber(L, (lua_Number)st.zoom_fraction);
    lua_setfield(L, -2, "zoom_fraction");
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
    sid = player_spawn_id(ply);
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
    sid = player_spawn_id(ply);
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
    if (ply && g_we && g_we->weapon_spin_impulse && isfinite(dps) && isfinite(target_delta)) {
        ok = g_we->weapon_spin_impulse(ply, dps, target_delta);
    }
    lua_pushboolean(L, ok);
    return 1;
}

/* =================================================== weapon hook glue */

typedef struct weap_hook_ctx {
    sh_script_handle ply_h;
    const char *wep1;
    const char *wep2;
    int fire_mode;
    int suppress;
} weap_hook_ctx;

static int push_fire(lua_State *L, void *raw)
{
    weap_hook_ctx *c = (weap_hook_ctx *)raw;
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
        ((weap_hook_ctx *)raw)->suppress = 1;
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
    weap_hook_ctx ctx;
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

#include "script_api_weapon.gen.h"

void sh_script_weapon_register(void)
{
    if (g_weap_registered) return;
    g_weap_registered = 1;
    sh_script_api_add_rows(k_api_weapon, K_API_WEAPON_COUNT);
    sh_script_api_add_closer(sh_script_weapon_reset);
    sh_script_api_add_ticker(sh_script_weapon_tick);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void          (*select_weap_fn)(void *player, void *cur_wep, void *new_wep, unsigned char instant);
typedef unsigned char (*init_for_fire_fn)(void *weapon, void *attacker, void *target,
                                          const float *muzzlePos, const float *muzzleAxis, void *fp);
typedef unsigned char (*hands_set_action_fn)(void *hands, const char *caller, int line, int action);
typedef void          (*hands_play_custom_fn)(void *hands, int custom_anim, int custom_weapon_anim);
typedef void          (*hands_clear_action_fn)(void *hands, const char *caller, int line);
typedef int           (*hands_get_state_fn)(void *hands, unsigned char include_transitioning);
typedef unsigned char (*hands_select_weapon_fn)(void *hands, int slot, void *weapon, unsigned char instant);
typedef void          (*hands_show_hide_mesh_fn)(void *hands, int slot, const char *mesh_name, unsigned char show);
typedef int           (*model_get_mesh_index_fn)(void *render_model, const char *mesh_name);
typedef unsigned char (*hands_item_muzzle_fn)(void *hands_item, void *hands, float out_pos[3], float out_axis[9]);
typedef unsigned char (*hands_web_change_fn)(void *web_animator, const char *subweb, const char *state,
                                             int flags, int blend_frames, int extra);
typedef void         *(*inv_find_by_decl_fn)(void *inv, const void *decl);
typedef void         *(*inv_get_item_fn)(void *inv, int index);
typedef void         *(*wep_get_ammo_item_fn)(void *inv, const void *weapon_decl);
typedef float         (*player_get_zoom_frac_fn)(void *player);
typedef void          (*player_clear_zoom_fn)(void *player);
typedef unsigned char (*hands_should_intro_fn)(void *hands, void *weapon);
typedef void          (*give_item_do_action_fn)(void *action, void *activator);
typedef unsigned char (*useable_item_give_fn)(void *comp, void *user, const void *item_entry);

static select_weap_fn          g_fn_select;
static init_for_fire_fn        g_fn_init_for_fire;
static hands_set_action_fn     g_fn_hands_set_action;
static hands_play_custom_fn    g_fn_hands_play_custom;
static hands_clear_action_fn   g_fn_hands_clear_action;
static hands_get_state_fn      g_fn_hands_get_state;
static hands_select_weapon_fn  g_fn_hands_select_weapon;
static hands_show_hide_mesh_fn g_fn_hands_show_hide_mesh;
static model_get_mesh_index_fn g_fn_model_get_mesh_index;
static hands_item_muzzle_fn    g_fn_hands_item_muzzle;
static hands_web_change_fn     g_fn_hands_web_change;
static inv_find_by_decl_fn     g_fn_inv_find_by_decl;
static inv_get_item_fn         g_fn_inv_get_item;
static wep_get_ammo_item_fn    g_fn_wep_get_ammo_item;
static player_get_zoom_frac_fn g_fn_player_get_zoom_frac;
static player_clear_zoom_fn    g_fn_player_clear_zoom;
static hands_should_intro_fn   g_fn_should_intro;
static give_item_do_action_fn  g_fn_give_item_do_action;
static useable_item_give_fn    g_fn_useable_item_give;

static void *g_tramp_select;
static void *g_tramp_init_for_fire;
static void *g_tramp_should_intro;
static void *g_tramp_give_item_do_action;
static void *g_tramp_useable_wep_give;
static int   g_select_hooked;
static int   g_fire_hooked;
static int   g_intro_hooks_attempted;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static uint8_t *player_hands_ptr(void *player)
{
    return player ? ((uint8_t *)player + SH_PLAYER_HANDS_OFF) : NULL;
}

static uint8_t *hands_item_ptr(uint8_t *hands, int slot)
{
    if (!hands) return NULL;
    if (slot == SH_HANDS_SLOT_RIGHT) return hands + SH_HANDS_RIGHT_ITEM_OFF;
    if (slot == SH_HANDS_SLOT_LEFT)  return hands + SH_HANDS_LEFT_ITEM_OFF;
    if (slot == SH_HANDS_SLOT_HEAD)  return hands + SH_HANDS_HEAD_ITEM_OFF;
    return NULL;
}

static void *player_inventory(void *player)
{
    void *inv = NULL;
    if (!player) return NULL;
    __try {
        void **vt = *(void ***)player;
        typedef void *(*get_inv_fn)(void *);
        get_inv_fn get_inv = (get_inv_fn)vt[0x660u / sizeof(void *)];
        if (get_inv) inv = get_inv(player);
    } __except (av_only(GetExceptionCode())) {
        inv = NULL;
    }
    return inv;
}

static int weapon_decl_name(const void *wep, char *out, size_t cap)
{
    const char *s = NULL;
    const sh_script_engine *e = sh_script_api_engine();
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!wep) return 0;
    __try {
        const void *decl = *(const void *const *)((const uint8_t *)wep + 0x30u);
        if (decl) s = sh_script_reflect_name_of(decl);
        if (s && s[0]) strncpy_s(out, cap, s, _TRUNCATE);
    } __except (av_only(GetExceptionCode())) {
        out[0] = 0;
    }
    if (!out[0] && e && e->def_name) {
        (void)e->def_name((void *)wep, out, cap);
    }
    return out[0] != 0;
}

static void *player_equipped_weapon(void *player)
{
    void *wep = NULL;
    if (!player) return NULL;
    __try {
        void **vt = *(void ***)player;
        typedef int (*get_slot_fn)(void *);
        typedef void *(*get_eq_fn)(void *, int);
        get_slot_fn get_slot = (get_slot_fn)vt[0xB20u / sizeof(void *)];
        get_eq_fn get_eq = (get_eq_fn)vt[0x678u / sizeof(void *)];
        int slot = get_slot ? get_slot(player) : 0;
        if (get_eq) wep = get_eq(player, slot);
    } __except (av_only(GetExceptionCode())) {
        wep = NULL;
    }
    return wep;
}

static int we_active_weapon(void *player, char *out, size_t cap)
{
    void *wep = player_equipped_weapon(player);
    return wep ? weapon_decl_name(wep, out, cap) : 0;
}

static int we_give_weapon(void *player, const char *decl_name)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *decl;
    sh_script_earg a[2] = {0};
    sh_script_earg s[2] = {0};
    if (!player || !decl_name || !decl_name[0] || !e || !e->decl) return 0;
    decl = e->decl("weapon", decl_name);
    if (!decl) decl = e->decl("entityDef", decl_name);
    if (decl) {
        a[0].type = 'd'; a[0].p = decl;
        a[1] = sh_script_earg_int(1);
        if (sh_script_api_event(player, "giveItem", a, 2, NULL)) return 1;
    }
    /* Fallback: giveInventoryItem(string declName, int count) per engine event signature. */
    s[0] = sh_script_earg_text('s', decl_name);
    s[1] = sh_script_earg_int(1);
    return sh_script_api_event(player, "giveInventoryItem", s, 2, NULL);
}

static void *find_weapon_in_inventory(void *player, const char *decl_name)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *inv, *decl, *found = NULL;
    if (!player || !decl_name || !decl_name[0] || !g_fn_inv_find_by_decl || !e || !e->decl) return NULL;
    inv = player_inventory(player);
    if (!inv) return NULL;
    decl = e->decl("weapon", decl_name);
    if (!decl) decl = e->decl("entityDef", decl_name);
    if (!decl) return NULL;
    __try {
        found = g_fn_inv_find_by_decl(inv, decl);
    } __except (av_only(GetExceptionCode())) {
        found = NULL;
    }
    return found;
}

static int we_select_weapon(void *player, const char *decl_name)
{
    void *new_wep;
    sh_script_earg a;
    if (!player || !decl_name || !decl_name[0]) return 0;
    new_wep = find_weapon_in_inventory(player, decl_name);
    if (new_wep) {
        if (g_fn_select) {
            void *cur_wep = player_equipped_weapon(player);
            int ok = 0;
            __try {
                g_fn_select(player, cur_wep, new_wep, 0);
                ok = 1;
            } __except (av_only(GetExceptionCode())) {
                ok = 0;
            }
            if (ok) return 1;
        }
        if (g_fn_hands_select_weapon) {
            uint8_t *hands = player_hands_ptr(player);
            int ok = 0;
            __try {
                if (hands) ok = g_fn_hands_select_weapon(hands, SH_HANDS_SLOT_RIGHT, new_wep, 0) ? 1 : 0;
            } __except (av_only(GetExceptionCode())) {
                ok = 0;
            }
            if (ok) return 1;
        }
    }
    a = sh_script_earg_text('s', decl_name);
    return sh_script_api_event(player, "selectWeapon", &a, 1, NULL);
}

static int we_hands_clear_action(void *player)
{
    uint8_t *hands = player_hands_ptr(player);
    int ok = 0;
    if (!hands) return 0;
    __try {
        if (g_fn_hands_clear_action) {
            g_fn_hands_clear_action(hands, "script", 0);
            ok = 1;
        } else {
            *(int *)(hands + SH_HANDS_PENDING_ACTION_OFF) = 0;
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int we_hands_state(void *player, sh_hands_state_info *out);

static int we_hands_play_action(void *player, const sh_hands_action_req *req)
{
    uint8_t *hands = player_hands_ptr(player);
    int ok = 0;
    if (!hands || !req) return 0;
    __try {
        if (req->kind == SH_HANDS_REQ_CLEAR) {
            return we_hands_clear_action(player);
        } else if (req->kind == SH_HANDS_REQ_PENDING_ACTION) {
            if (g_fn_hands_set_action) {
                g_fn_hands_set_action(hands, "script", 0, req->action_id);
                ok = 1;
            }
        } else if (req->kind == SH_HANDS_REQ_CUSTOM_ANIM) {
            if (g_fn_hands_play_custom) {
                g_fn_hands_play_custom(hands, req->custom_anim, req->custom_weapon_anim);
                ok = 1;
            }
        } else if (req->kind == SH_HANDS_REQ_ANIMWEB_STATE) {
            if (g_fn_hands_web_change && req->subweb && req->state) {
                const char *sw = req->subweb;
                sh_hands_state_info st;
                if (!sw[0] || (sw[0] == '*' && !sw[1])) {
                    memset(&st, 0, sizeof st);
                    if (we_hands_state(player, &st) && st.subweb[0]) sw = st.subweb;
                    else sw = NULL;
                }
                if (sw && sw[0]) {
                    ok = g_fn_hands_web_change(hands + SH_HANDS_WEB_OFF, sw, req->state,
                                               req->flags, req->blend_frames, 0) ? 1 : 0;
                }
                if (!ok && !_stricmp(req->state, "generic_unhide_mod_select") && g_fn_hands_set_action) {
                    g_fn_hands_set_action(hands, "script", 0, 11); /* fallback: HANDSACTION_BRINGUP */
                    ok = 1;
                }
            }
        }
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int we_hands_state(void *player, sh_hands_state_info *out)
{
    uint8_t *hands = player_hands_ptr(player);
    int ok = 0;
    if (!hands || !out) return 0;
    memset(out, 0, sizeof *out);
    out->state_id = -1;
    __try {
        const uint8_t *web;
        int16_t node_idx;
        if (g_fn_hands_get_state) {
            out->state_id = g_fn_hands_get_state(hands, 1);
        } else {
            out->state_id = *(const int *)(hands + SH_HANDS_DEST_STATE_OFF);
        }
        out->pending_action_id = *(const int *)(hands + SH_HANDS_PENDING_ACTION_OFF);
        web = *(const uint8_t *const *)(hands + SH_HANDS_WEB_DECL_OFF);
        node_idx = *(const int16_t *)(hands + SH_HANDS_WEB_NODE_OFF);
        if (web && node_idx >= 0) {
            int node_count = *(const int *)(web + 0x60u);
            const uint8_t *const *nodes = *(const uint8_t *const *const *)(web + 0x58u);
            if (nodes && node_idx < node_count && nodes[node_idx]) {
                const uint8_t *node = nodes[node_idx];
                int16_t si = *(const int16_t *)(node + 2);
                int16_t ti = *(const int16_t *)(node + 4);
                const uint8_t *subwebs = *(const uint8_t *const *)(web + 0x70u);
                int subweb_count = *(const int *)(web + 0x78u);
                const char *const *states = *(const char *const *const *)(web + 0x88u);
                int state_count = *(const int *)(web + 0x90u);
                if (subwebs && si >= 0 && si < subweb_count) {
                    const char *sw = *(const char *const *)(subwebs + (size_t)si * 0x38u + 0x18u);
                    if (sw && sw[0]) strncpy_s(out->subweb, sizeof out->subweb, sw, _TRUNCATE);
                }
                if (states && ti >= 0 && ti < state_count) {
                    const char *st = states[ti];
                    if (st && st[0]) strncpy_s(out->node, sizeof out->node, st, _TRUNCATE);
                }
            }
        }
        ok = 1;
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    if (ok) (void)we_active_weapon(player, out->weapon, sizeof out->weapon);
    return ok;
}

static void *hands_slot_render_model(uint8_t *hands, int slot)
{
    if (!hands) return NULL;
    if (slot == SH_HANDS_SLOT_HANDS) {
        return *(void *const *)(hands + SH_HANDS_MODEL_OFF);
    }
    {
        uint8_t *item = hands_item_ptr(hands, slot);
        if (!item) return NULL;
        return *(void *const *)(item + SH_HANDS_ITEM_MODEL_OFF);
    }
}

static int we_weapon_set_submesh(void *player, int slot, const char *mesh_name, int visible, int *out_prev)
{
    uint8_t *hands = player_hands_ptr(player);
    int ok = 0;
    if (!hands || !mesh_name || !mesh_name[0] || !g_fn_model_get_mesh_index) return 0;
    __try {
        void *model = hands_slot_render_model(hands, slot);
        int idx = model ? g_fn_model_get_mesh_index(model, mesh_name) : -1;
        /* If targeting the right weapon slot and mesh wasn't on the weapon model,
         * check the 1P arms model at hands + 0x2B8 as a convenience fallback. */
        int use_hands_fallback = 0;
        if (idx < 0 && slot == SH_HANDS_SLOT_RIGHT) {
            void *arms = *(void *const *)(hands + SH_HANDS_MODEL_OFF);
            if (arms && arms != model) {
                idx = g_fn_model_get_mesh_index(arms, mesh_name);
                if (idx >= 0) {
                    model = arms;
                    use_hands_fallback = 1;
                }
            }
        }
        if (model && idx >= 0 && idx < 64) {
            uint64_t *mask = (uint64_t *)((uint8_t *)model + SH_MODEL_VISIBLE_MASK_OFF);
            uint64_t bit = 1ULL << (unsigned)(idx & 63);
            int prev = ((*mask) & bit) ? 1 : 0;
            if (out_prev) *out_prev = prev;
            if (slot != SH_HANDS_SLOT_HANDS && !use_hands_fallback && g_fn_hands_show_hide_mesh) {
                g_fn_hands_show_hide_mesh(hands, slot, mesh_name, visible ? 1 : 0);
            } else {
                if (visible) *mask |= bit;
                else         *mask &= ~bit;
            }
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

/* Locate an idAmmoItem* for weapon_ammo / set_weapon_ammo.
 * ammo_name == NULL or "active": weapon's active ammo item (vtbl +0x3F0)
 * ammo_name == "clip":           weapon's clip ammo item (vtbl +0x3F8)
 * ammo_name == "reserve":        inventory reserve pool via WeaponGetAmmoItem
 * otherwise:                     named ammo decl via decl manager + InventoryFindByDecl */
static void *resolve_ammo_item(void *player, void *weapon, const char *ammo_name, void **out_reserve)
{
    void *item = NULL;
    void *reserve = NULL;
    const sh_script_engine *e = sh_script_api_engine();
    if (out_reserve) *out_reserve = NULL;
    if (!player) return NULL;
    __try {
        void *inv = player_inventory(player);
        int fire_mode = 0;
        const void *wep_decl = NULL;
        typedef void *(*get_ammo_fn)(void *, int);

        if (weapon) {
            fire_mode = *(const int *)((const uint8_t *)weapon + SH_WEAPON_FIRE_MODE_OFF);
            if (fire_mode < 0 || fire_mode > 1) fire_mode = 0;
            wep_decl = *(const void *const *)((const uint8_t *)weapon + 0x30u);
            if (inv && wep_decl && g_fn_wep_get_ammo_item) {
                reserve = g_fn_wep_get_ammo_item(inv, wep_decl);
            }
        }

        if (!ammo_name || !ammo_name[0] || !_stricmp(ammo_name, "active")) {
            if (weapon) {
                void **vt = *(void ***)weapon;
                get_ammo_fn fn = (get_ammo_fn)vt[0x3F0u / sizeof(void *)];
                if (fn) item = fn(weapon, fire_mode);
            }
            if (!item) item = reserve;
        } else if (!_stricmp(ammo_name, "clip")) {
            if (weapon) {
                void **vt = *(void ***)weapon;
                get_ammo_fn fn = (get_ammo_fn)vt[0x3F8u / sizeof(void *)];
                if (fn) item = fn(weapon, fire_mode);
            }
        } else if (!_stricmp(ammo_name, "reserve")) {
            item = reserve;
            if (!item && weapon) {
                void **vt = *(void ***)weapon;
                get_ammo_fn fn = (get_ammo_fn)vt[0x3F0u / sizeof(void *)];
                if (fn) item = fn(weapon, fire_mode);
            }
        } else if (inv && g_fn_inv_find_by_decl && e && e->decl) {
            void *decl = e->decl("ammo", ammo_name);
            if (!decl) decl = e->decl("entityDef", ammo_name);
            if (decl) item = g_fn_inv_find_by_decl(inv, decl);
            reserve = item;
        }
    } __except (av_only(GetExceptionCode())) {
        item = NULL;
        reserve = NULL;
    }
    if (out_reserve) *out_reserve = reserve;
    return item;
}

static int ammo_item_read(void *ammo_item, int *out_count, int *out_max)
{
    int ok = 0;
    if (!ammo_item) return 0;
    __try {
        void **vt = *(void ***)ammo_item;
        typedef int (*get_int_fn)(void *);
        get_int_fn get_cnt = (get_int_fn)vt[0x90u / sizeof(void *)];
        get_int_fn get_max = (get_int_fn)vt[0x98u / sizeof(void *)];
        if (get_cnt) {
            if (out_count) *out_count = get_cnt(ammo_item);
            if (out_max)   *out_max   = get_max ? get_max(ammo_item) : 0;
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int we_weapon_ammo(void *player, const char *ammo_name, sh_weapon_ammo_info *out)
{
    void *wep, *reserve = NULL, *item;
    int rcnt = 0, rmax = 0;
    if (!player || !out) return 0;
    memset(out, 0, sizeof *out);
    wep = player_equipped_weapon(player);
    item = resolve_ammo_item(player, wep, ammo_name, &reserve);
    if (!item || !ammo_item_read(item, &out->count, &out->max_count)) return 0;
    if (reserve && reserve != item && ammo_item_read(reserve, &rcnt, &rmax)) {
        out->reserve = rcnt;
    } else {
        out->reserve = out->count;
    }
    return 1;
}

static const void *ammo_item_shared_pool(const void *ammo_item)
{
    const uint8_t *decl;
    if (!ammo_item) return NULL;
    decl = *(const uint8_t *const *)((const uint8_t *)ammo_item + 0x30u);
    if (!decl) return NULL;
    return *(const void *const *)(decl + SH_DECL_AMMO_SHARED_POOL_OFF);
}

static int ammo_item_set_count(void *ammo_item, int amount)
{
    void **vt;
    typedef int  (*get_int_fn)(void *);
    typedef void (*set_cnt_fn)(void *, int, unsigned char);
    get_int_fn get_max;
    set_cnt_fn set_cnt;
    int clamped = amount;
    if (!ammo_item || amount < 0) return 0;
    vt = *(void ***)ammo_item;
    if (!vt) return 0;
    get_max = (get_int_fn)vt[0x98u / sizeof(void *)];
    set_cnt = (set_cnt_fn)vt[0xA8u / sizeof(void *)];
    if (!set_cnt) return 0;
    if (get_max) {
        int mx = get_max(ammo_item);
        if (mx > 0 && clamped > mx) clamped = mx;
    }
    set_cnt(ammo_item, clamped, 1);
    return 1;
}

static int we_set_ammo_on_weapon(void *player, void *wep, const char *ammo_name, int amount)
{
    void *reserve = NULL, *item;
    int is_clip_query;
    int ok = 0;
    if (!player || amount < 0) return 0;
    is_clip_query = (!ammo_name || !ammo_name[0] ||
                     !_stricmp(ammo_name, "active") || !_stricmp(ammo_name, "clip"));
    if (is_clip_query && wep) {
        uint32_t vslot = (ammo_name && !_stricmp(ammo_name, "clip")) ? 0x3F8u : 0x3F0u;
        __try {
            typedef void *(*get_ammo_fn)(void *, int);
            void **vt = *(void ***)wep;
            get_ammo_fn fn = vt ? (get_ammo_fn)vt[vslot / sizeof(void *)] : NULL;
            if (fn) {
                void *item0 = fn(wep, 0);
                void *item1 = fn(wep, 1);
                if (item0) {
                    if (ammo_item_set_count(item0, amount)) ok = 1;
                    /* SnapMap noAmmoCache weapons with sharedAmmoPoolDecl == NULL
                     * hold independent idAmmoItem instances for fireMode 0 and 1;
                     * keep both clips in sync whenever they share the same pool
                     * (including both NULL). */
                    if (item1 && item1 != item0 &&
                        ammo_item_shared_pool(item0) == ammo_item_shared_pool(item1)) {
                        (void)ammo_item_set_count(item1, amount);
                    }
                } else if (item1) {
                    if (ammo_item_set_count(item1, amount)) ok = 1;
                }
            }
        } __except (av_only(GetExceptionCode())) {
            ok = 0;
        }
        if (ok) return 1;
    }
    item = resolve_ammo_item(player, wep, ammo_name, &reserve);
    if (!item) return 0;
    __try {
        ok = ammo_item_set_count(item, amount);
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int we_set_weapon_ammo(void *player, const char *ammo_name, int amount)
{
    return we_set_ammo_on_weapon(player, player_equipped_weapon(player), ammo_name, amount);
}

static int we_set_weapon_ammo_for(void *player, const char *weapon_decl, const char *ammo_name, int amount)
{
    void *wep;
    if (weapon_decl && weapon_decl[0]) {
        wep = find_weapon_in_inventory(player, weapon_decl);
        if (!wep) return 0;
    } else {
        wep = player_equipped_weapon(player);
    }
    return we_set_ammo_on_weapon(player, wep, ammo_name, amount);
}

static int we_has_weapon(void *player, const char *decl_name)
{
    return find_weapon_in_inventory(player, decl_name) != NULL ? 1 : 0;
}

static int we_weapons(void *player, char out[][256], int max_weapons)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *inv;
    int count = 0, i, n = 0;
    if (!player || !out || max_weapons <= 0 || !g_fn_inv_get_item) return 0;
    inv = player_inventory(player);
    if (!inv) return 0;
    __try {
        count = *(const int *)((const uint8_t *)inv + 8u);
    } __except (av_only(GetExceptionCode())) {
        count = 0;
    }
    if (count < 0) count = 0;
    if (count > 256) count = 256;
    for (i = 0; i < count && n < max_weapons; i++) {
        void *item = NULL;
        int is_wep = 0;
        char wname[256] = "";
        int j, dup = 0;
        __try {
            item = g_fn_inv_get_item(inv, i);
        } __except (av_only(GetExceptionCode())) {
            item = NULL;
        }
        if (!item) continue;
        if (e && e->is_class) {
            int r = e->is_class(item, "idWeapon");
            if (r == 1) is_wep = 1;
            else if (r == 0) continue;
        }
        if (!weapon_decl_name(item, wname, sizeof wname) || !wname[0]) continue;
        if (!is_wep && e && e->decl) {
            const void *item_decl = NULL;
            void *wdecl = e->decl("weapon", wname);
            __try {
                item_decl = *(const void *const *)((const uint8_t *)item + 0x30u);
            } __except (av_only(GetExceptionCode())) {
                item_decl = NULL;
            }
            if (wdecl && item_decl == wdecl) is_wep = 1;
        }
        if (!is_wep) continue;
        for (j = 0; j < n && !dup; j++) dup = !_stricmp(out[j], wname);
        if (dup) continue;
        strncpy_s(out[n], 256, wname, _TRUNCATE);
        n++;
    }
    return n;
}

static int perk_list_contains(const uint8_t *list_ptr, int count, size_t stride,
                              const void *target_decl, const char *decl_name)
{
    int i;
    if (!list_ptr || count <= 0) return 0;
    if (count > 512) count = 512;
    for (i = 0; i < count; i++) {
        const void *p = *(const void *const *)(list_ptr + (size_t)i * stride);
        if (!p) continue;
        if (target_decl && p == target_decl) return 1;
        if (decl_name && decl_name[0]) {
            const char *nm = sh_script_reflect_name_of(p);
            if (nm && !_stricmp(nm, decl_name)) return 1;
        }
    }
    return 0;
}

static int player_perk_query(void *player, const char *decl_name, int active_only)
{
    const sh_script_engine *e = sh_script_api_engine();
    const void *decl = NULL;
    int found = 0;
    if (!player || !decl_name || !decl_name[0]) return 0;
    if (e && e->decl) {
        decl = e->decl("perks", decl_name);
        if (!decl) decl = e->decl("perk", decl_name);
    }
    __try {
        const uint8_t *pc = (const uint8_t *)player + SH_PLAYER_PERK_COMP_OFF;
        const uint8_t *active_list = *(const uint8_t *const *)(pc + SH_PERK_COMP_ACTIVE_LIST_OFF);
        int active_num = *(const int *)(pc + SH_PERK_COMP_ACTIVE_NUM_OFF);
        if (perk_list_contains(active_list, active_num, SH_PERK_ACTIVE_INFO_STRIDE, decl, decl_name)) {
            found = 1;
        } else if (!active_only) {
            const uint8_t *avail_list = *(const uint8_t *const *)(pc + SH_PERK_COMP_AVAIL_LIST_OFF);
            int avail_num = *(const int *)(pc + SH_PERK_COMP_AVAIL_NUM_OFF);
            if (perk_list_contains(avail_list, avail_num, sizeof(void *), decl, decl_name)) {
                found = 1;
            }
        }
    } __except (av_only(GetExceptionCode())) {
        found = 0;
    }
    return found;
}

static int we_has_perk(void *player, const char *decl_name)
{
    return player_perk_query(player, decl_name, 0);
}

static int we_perk_active(void *player, const char *decl_name)
{
    return player_perk_query(player, decl_name, 1);
}

static int we_remove_weapon(void *player, const char *decl_name, void *decl_ptr)
{
    const char *name = (decl_name && decl_name[0]) ? decl_name : NULL;
    char name_buf[256] = "";
    sh_script_earg a[2] = {0};
    if (!player) return 0;
    if (!name && decl_ptr) {
        __try {
            const char *s = *(const char *const *)((const uint8_t *)decl_ptr + 0x08u);
            if (s && s[0]) {
                strncpy_s(name_buf, sizeof name_buf, s, _TRUNCATE);
                name = name_buf;
            }
        } __except (av_only(GetExceptionCode())) {
            name = NULL;
        }
    }
    if (!name || !name[0]) return 0;
    /* Engine event signature: removeInventoryItem(string declName, int count). */
    a[0] = sh_script_earg_text('s', name);
    a[1] = sh_script_earg_int(1);
    return sh_script_api_event(player, "removeInventoryItem", a, 2, NULL);
}

static int player_is_dead_or_incapacitated(void *player)
{
    int blocked = 0;
    if (!player) return 1;
    __try {
        typedef unsigned char (*player_flag_fn)(void *);
        void **vt = *(void ***)player;
        if (vt) {
            player_flag_fn is_dead  = (player_flag_fn)vt[SH_PLAYER_VT_IS_DEAD  / sizeof(void *)];
            player_flag_fn is_incap = (player_flag_fn)vt[SH_PLAYER_VT_IS_INCAP / sizeof(void *)];
            if ((is_dead && is_dead(player) != 0) || (is_incap && is_incap(player) != 0)) {
                blocked = 1;
            }
        }
    } __except (av_only(GetExceptionCode())) {
        blocked = 1;
    }
    return blocked;
}

static void player_clear_active_zoom(void *player, void *cur_wep)
{
    if (!player || !g_fn_player_clear_zoom) return;
    __try {
        int zooming = ((*(const uint8_t *)((const uint8_t *)player + SH_PLAYER_ZOOM_FLAGS_OFF)) & 2u) != 0;
        int wep_zoomed = cur_wep ? (((*(const uint8_t *)((const uint8_t *)cur_wep + SH_WEAPON_ZOOMED_OFF)) & 1u) != 0) : 0;
        float zf = g_fn_player_get_zoom_frac ? g_fn_player_get_zoom_frac(player) : 0.0f;
        if (zooming || wep_zoomed || (isfinite(zf) && zf > 0.001f)) {
            g_fn_player_clear_zoom(player);
        }
    } __except (av_only(GetExceptionCode())) {
        /* keep swap safe if zoom state cannot be read */
    }
}

static int we_swap_weapon_variant(void *player, const char *decl_name, int instant, int give, int take_old)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *cur_wep, *new_wep;
    const void *old_decl = NULL;
    const void *new_decl = NULL;
    const void *target_decl = NULL;
    char old_name[256] = "";
    uint32_t sid;
    int ok = 0, already_removed_old = 0;
    if (!player || !decl_name || !decl_name[0]) return 0;
    if (sh_script_api_kind(player) != SH_SCRIPT_KIND_PLAYER) return 0;
    if (player_is_dead_or_incapacitated(player)) return 0;
    sid = player_spawn_id(player);
    cur_wep = player_equipped_weapon(player);
    if (cur_wep) {
        (void)weapon_decl_name(cur_wep, old_name, sizeof old_name);
        __try {
            old_decl = *(const void *const *)((const uint8_t *)cur_wep + 0x30u);
        } __except (av_only(GetExceptionCode())) {
            old_decl = NULL;
        }
    }
    /* Cancel any active zoom/FOV transition before removing or switching weapons
     * so swapping mid-zoom cannot leave FOV or weapon zoom flags stuck. */
    player_clear_active_zoom(player, cur_wep);
    new_wep = find_weapon_in_inventory(player, decl_name);
    if (!new_wep && give) {
        if (e && e->decl) {
            target_decl = e->decl("weapon", decl_name);
            if (!target_decl) target_decl = e->decl("entityDef", decl_name);
        }
        if (!target_decl) return 0;
        /* When replacing the outgoing weapon (take_old) and the target is not in
         * inventory yet, remove old_decl first so giveItem never fails or drops an
         * unrelated weapon when the player is at maxWeaponSlots. */
        if (take_old && cur_wep && old_decl && old_decl != target_decl) {
            if (we_remove_weapon(player, old_name[0] ? old_name : NULL, (void *)old_decl)) {
                already_removed_old = 1;
            }
        }
        (void)we_give_weapon(player, decl_name);
        new_wep = find_weapon_in_inventory(player, decl_name);
        if (!new_wep && already_removed_old && old_name[0]) {
            /* Restore the outgoing weapon if giving the new variant failed. */
            (void)we_give_weapon(player, old_name);
            return 0;
        }
    }
    if (new_wep) {
        __try {
            new_decl = *(const void *const *)((const uint8_t *)new_wep + 0x30u);
            /* Mark intro already played so variant swaps never hijack the mod-swap anim with bringup_intro. */
            *((uint8_t *)new_wep + SH_WEAPON_PLAYED_INTRO_OFF) = 1u;
        } __except (av_only(GetExceptionCode())) {
            new_decl = NULL;
        }
    }
    {
        uint8_t *hands = player_hands_ptr(player);
        if (hands) {
            __try {
                uint8_t *hf = hands + SH_HANDS_FLAGS_INTRO_OFF;
                *hf = (uint8_t)(*hf & (uint8_t)~0xC0u);
            } __except (av_only(GetExceptionCode())) {}
        }
    }
    (void)instant;
    sh_script_weapon_cancel_take(sid, new_wep, (void *)new_decl, decl_name);
    if (new_wep && g_fn_select) {
        void *sel_cur = already_removed_old ? player_equipped_weapon(player) : cur_wep;
        __try {
            /* 4th arg (idHands+0x10308) is forceIntroBringup, NOT instant: passing 1
             * unconditionally plays bringup_intro (ignoring hasIntroBringup/playedIntroBringUp). */
            g_fn_select(player, sel_cur, new_wep, 0);
            ok = 1;
        } __except (av_only(GetExceptionCode())) {
            ok = 0;
        }
    } else if (new_wep && g_fn_hands_select_weapon) {
        uint8_t *hands = player_hands_ptr(player);
        __try {
            if (hands) ok = g_fn_hands_select_weapon(hands, SH_HANDS_SLOT_RIGHT, new_wep, 0) ? 1 : 0;
        } __except (av_only(GetExceptionCode())) {
            ok = 0;
        }
    } else {
        ok = we_select_weapon(player, decl_name);
    }
    if (ok && take_old && !already_removed_old && old_decl && cur_wep && cur_wep != new_wep) {
        void *now_wep = player_equipped_weapon(player);
        if (now_wep && now_wep != cur_wep) {
            (void)we_remove_weapon(player, old_name[0] ? old_name : NULL, (void *)old_decl);
        } else {
            (void)sh_script_weapon_queue_take(sid, cur_wep, (void *)old_decl, old_name);
        }
    }
    return ok;
}

static int we_weapon_state(void *player, sh_weapon_state_info *out)
{
    void *wep;
    int ok = 0;
    if (!player || !out) return 0;
    memset(out, 0, sizeof *out);
    wep = player_equipped_weapon(player);
    if (!wep) return 0;
    (void)weapon_decl_name(wep, out->weapon, sizeof out->weapon);
    __try {
        const uint8_t *w = (const uint8_t *)wep;
        const uint8_t *p = (const uint8_t *)player;
        int fm = *(const int *)(w + SH_WEAPON_FIRE_MODE_OFF);
        float hands_zoom = *(const float *)(p + SH_PLAYER_ZOOM_FRAC_OFF);
        float zf = (isfinite(hands_zoom) && hands_zoom > 0.0f) ? (hands_zoom > 1.0f ? 1.0f : hands_zoom) : 0.0f;
        out->fire_mode        = (fm == 1) ? 1 : 0;
        out->zoomed           = ((*(const uint8_t *)(w + SH_WEAPON_ZOOMED_OFF)) & 1u) != 0 ? 1 : 0;
        if (g_fn_player_get_zoom_frac) {
            float fov_zoom = g_fn_player_get_zoom_frac(player);
            if (isfinite(fov_zoom)) {
                if (fov_zoom < 0.0f) fov_zoom = 0.0f;
                if (fov_zoom > 1.0f) fov_zoom = 1.0f;
                if (fov_zoom > zf) zf = fov_zoom;
            }
        } else if (out->zoomed && zf <= 0.0f) {
            zf = 1.0f;
        }
        out->zoom_fraction    = zf;
        out->heat_glow        = *(const float *)(w + SH_WEAPON_HEAT_GLOW_OFF);
        out->heat             = *(const float *)(w + SH_WEAPON_HEAT_OFF);
        out->overheat_ms      = *(const int *)(w + SH_WEAPON_OVERHEAT_MS_OFF);
        out->cooling_delay_ms = *(const int *)(w + SH_WEAPON_COOLING_DELAY_OFF);
        out->charge_state     = *(const int *)(w + SH_WEAPON_CHARGE_STATE_OFF);
        out->charge           = *(const float *)(w + SH_WEAPON_CHARGE_OFF);
        out->spin_degs        = *(const float *)(w + SH_WEAPON_SPIN_DEGS_OFF);
        out->spin_dps         = *(const float *)(w + SH_WEAPON_SPIN_DPS_OFF);
        ok = 1;
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int we_weapon_spin_impulse(void *player, float dps, float target_degs_delta)
{
    void *wep;
    int ok = 0;
    if (!player) return 0;
    wep = player_equipped_weapon(player);
    if (!wep) return 0;
    __try {
        uint8_t *w = (uint8_t *)wep;
        int fm = *(const int *)(w + SH_WEAPON_FIRE_MODE_OFF);
        const uint8_t *base_decl = *(const uint8_t *const *)(w + 0x30u);
        const uint8_t *mode_decl = *(const uint8_t *const *)(w + 0x1898u + (size_t)(fm == 1 ? 1 : 0) * 400u);
        if (!mode_decl) {
            mode_decl = (fm == 1 && base_decl) ? *(const uint8_t *const *)(base_decl + 0x480u) : base_decl;
        }
        if (dps != 0.0f) {
            float cur = *(float *)(w + SH_WEAPON_SPIN_DPS_OFF);
            float next = cur + dps;
            if (mode_decl) {
                float mn = *(const float *)(mode_decl + 0x454u);
                float mx = *(const float *)(mode_decl + 0x45Cu);
                if (mx > 0.0f && next > mx) next = mx;
                if (next < mn) next = mn;
            }
            *(float *)(w + SH_WEAPON_SPIN_DPS_OFF) = next;
        }
        if (target_degs_delta != 0.0f) {
            float degs = *(float *)(w + SH_WEAPON_SPIN_DEGS_OFF);
            float targ = *(float *)(w + SH_WEAPON_SPIN_TARGET_DEGS_OFF);
            if (target_degs_delta >= 360.0f) {
                /* Advance current angle by +1 deg ahead of target so idWeapon::UpdateAnimatedSpinnyThing
                 * (if target < degs: target += 360) performs one full 360 deg spin at perShotDegsPerSecond
                 * and halts cleanly back at target. */
                float nudged = targ + 1.0f;
                while (nudged >= 360.0f) nudged -= 360.0f;
                while (nudged < 0.0f) nudged += 360.0f;
                *(float *)(w + SH_WEAPON_SPIN_DEGS_OFF) = nudged;
            } else {
                float next_t = targ + target_degs_delta;
                while (next_t >= 360.0f) next_t -= 360.0f;
                while (next_t < 0.0f) next_t += 360.0f;
                *(float *)(w + SH_WEAPON_SPIN_TARGET_DEGS_OFF) = next_t;
                (void)degs;
            }
        }
        ok = 1;
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int we_weapon_muzzle_pos(void *player, int slot, float out_pos[3], float out_fwd[3])
{
    uint8_t *hands = player_hands_ptr(player);
    uint8_t *item = hands_item_ptr(hands, slot);
    float pos[3] = { 0, 0, 0 };
    float axis[9] = { 1, 0, 0,  0, 1, 0,  0, 0, 1 };
    int have_view = 0, got_muzzle = 0;
    if (!player || !out_pos || !out_fwd) return 0;
    __try {
        void **vt = *(void ***)player;
        typedef const float *(*get_vec_fn)(void *);
        get_vec_fn get_axis = (get_vec_fn)vt[0x368u / sizeof(void *)];
        get_vec_fn get_eye  = (get_vec_fn)vt[0x370u / sizeof(void *)];
        if (get_eye) {
            const float *eye = get_eye(player);
            if (eye) {
                pos[0] = eye[0]; pos[1] = eye[1]; pos[2] = eye[2];
                have_view = 1;
            }
        }
        if (get_axis) {
            const float *va = get_axis(player);
            if (va) {
                memcpy(axis, va, sizeof axis);
                have_view = 1;
            }
        }
        if (item && hands && g_fn_hands_item_muzzle) {
            got_muzzle = g_fn_hands_item_muzzle(item, hands, pos, axis) ? 1 : 0;
        }
    } __except (av_only(GetExceptionCode())) {
        got_muzzle = 0;
    }
    if (!got_muzzle && !have_view) return 0;
    {
        float fx = axis[0], fy = axis[1], fz = axis[2];
        float len = sqrtf(fx * fx + fy * fy + fz * fz);
        if (len > 1e-5f) {
            fx /= len; fy /= len; fz /= len;
        } else {
            fx = 1.0f; fy = 0.0f; fz = 0.0f;
        }
        out_pos[0] = pos[0]; out_pos[1] = pos[1]; out_pos[2] = pos[2];
        out_fwd[0] = fx;     out_fwd[1] = fy;     out_fwd[2] = fz;
    }
    return 1;
}

static sh_script_handle handle_for_weap_ply(void *player)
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

static int push_holster(lua_State *L, void *raw)
{
    weap_hook_ctx *c = (weap_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, c->wep1 ? c->wep1 : "");
    lua_pushstring(L, c->wep2 ? c->wep2 : "");
    return 3;
}

static int consume_holster(lua_State *L, int base, int nret, void *raw)
{
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        ((weap_hook_ctx *)raw)->suppress = 1;
        return 1;
    }
    return 0;
}

static int push_deploy(lua_State *L, void *raw)
{
    weap_hook_ctx *c = (weap_hook_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, c->wep1 ? c->wep1 : "");
    return 2;
}

static void detour_select_weapon(void *player, void *cur_wep, void *new_wep, unsigned char instant)
{
    select_weap_fn orig = (select_weap_fn)g_tramp_select;
    char old_name[256] = "", new_name[256] = "";
    int want_holster = sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_HOLSTER);
    int want_deploy = sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_DEPLOY);
    if (!want_holster && !want_deploy) {
        orig(player, cur_wep, new_wep, instant);
        if (g_pending_take_count > 0 || g_pending_swap_count > 0 || g_pending_idle_count > 0) sh_script_weapon_tick();
        return;
    }
    weapon_decl_name(cur_wep, old_name, sizeof old_name);
    weapon_decl_name(new_wep, new_name, sizeof new_name);
    if (want_holster && old_name[0]) {
        weap_hook_ctx ctx = { handle_for_weap_ply(player), old_name, new_name, 0, 0 };
        if (ctx.ply_h && sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_HOLSTER, push_holster, consume_holster, &ctx) && ctx.suppress)
            return;
    }
    orig(player, cur_wep, new_wep, instant);
    if (g_pending_take_count > 0 || g_pending_swap_count > 0 || g_pending_idle_count > 0) sh_script_weapon_tick();
    if (want_deploy && new_name[0]) {
        weap_hook_ctx ctx = { handle_for_weap_ply(player), new_name, NULL, 0, 0 };
        if (ctx.ply_h) sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_DEPLOY, push_deploy, NULL, &ctx);
    }
}

static unsigned char detour_init_for_fire(void *weapon, void *attacker, void *target,
                                          const float *muzzlePos, const float *muzzleAxis, void *fp)
{
    init_for_fire_fn orig = (init_for_fire_fn)g_tramp_init_for_fire;
    if (weapon && sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_FIRE)) {
        int is_holo = 0;
        if (fp) {
            __try {
                is_holo = sh_script_weapon_is_hologram_fp(fp);
            } __except (av_only(GetExceptionCode())) {
                is_holo = 0;
            }
        }
        if (!is_holo) {
            void *owner = NULL;
            if (attacker && sh_script_api_kind(attacker) == SH_SCRIPT_KIND_PLAYER) {
                owner = attacker;
            } else {
                __try {
                    void *po = *(void *const *)((const uint8_t *)weapon + SH_WEAPON_PLAYER_OWNER_OFF);
                    if (po && sh_script_api_kind(po) == SH_SCRIPT_KIND_PLAYER) owner = po;
                } __except (av_only(GetExceptionCode())) {
                    owner = NULL;
                }
            }
            if (owner) {
                sh_script_handle ply_h = handle_for_weap_ply(owner);
                char wname[256] = "";
                if (ply_h && weapon_decl_name(weapon, wname, sizeof wname)) {
                    int fm = 0;
                    __try {
                        fm = sh_script_weapon_fire_mode_of(weapon);
                    } __except (av_only(GetExceptionCode())) {
                        fm = 0;
                    }
                    if (!sh_script_weapon_fire_check_ex(ply_h, wname, fm, 0))
                        return 0;
                }
            }
        }
    }
    return orig(weapon, attacker, target, muzzlePos, muzzleAxis, fp);
}

static int hands_subweb_has_intro_node(const void *hands, const void *weapon, const void *wdecl)
{
    int fm = 0;
    int16_t sw_idx = -1;
    const uint8_t *web = NULL;
    if (!hands || !weapon) return 0;
    __try {
        fm = *(const int *)((const uint8_t *)weapon + SH_WEAPON_FIRE_MODE_OFF);
        if (fm < 0 || fm > 7) fm = 0;
        sw_idx = *(const int16_t *)((const uint8_t *)weapon + SH_WEAPON_SUBWEB_BASE_OFF +
                                    (size_t)fm * SH_WEAPON_SUBWEB_MODE_STRIDE);
        web = *(const uint8_t *const *)((const uint8_t *)hands + SH_HANDS_WEB_DECL_OFF);
        if (web && sw_idx >= 0) {
            int node_count = *(const int *)(web + 0x60u);
            const uint8_t *const *nodes = *(const uint8_t *const *const *)(web + 0x58u);
            const char *const *states = *(const char *const *const *)(web + 0x88u);
            int state_count = *(const int *)(web + 0x90u);
            if (nodes && states && node_count > 0 && node_count < 32768 && state_count > 0 && state_count < 4096) {
                int i;
                for (i = 0; i < node_count; i++) {
                    const uint8_t *node = nodes[i];
                    int16_t si, ti;
                    if (!node) continue;
                    si = *(const int16_t *)(node + 2);
                    if (si != sw_idx) continue;
                    ti = *(const int16_t *)(node + 4);
                    if (ti >= 0 && ti < state_count && states[ti] && !_stricmp(states[ti], "bringup_intro")) {
                        return 1;
                    }
                }
                return 0;
            }
        }
        {
            const uint8_t *sw_tbl = *(const uint8_t *const *)((const uint8_t *)hands + SH_HANDS_SUBWEB_TABLE_OFF);
            if (sw_tbl && sw_idx >= 0 && (uint16_t)sw_idx < 0x8000u) {
                uint16_t intro_node = *(const uint16_t *)(sw_tbl + (size_t)(uint16_t)sw_idx * SH_HANDS_SUBWEB_STRIDE +
                                                          SH_HANDS_SUBWEB_INTRO_NODE_OFF);
                return intro_node != 0xFFFFu ? 1 : 0;
            }
        }
        if (wdecl) {
            return (*(const uint8_t *)((const uint8_t *)wdecl + SH_DECL_WEAPON_USE_INTRO_OFF) != 0) ? 1 : 0;
        }
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    return 0;
}

static unsigned char detour_should_play_intro_bringup(void *hands, void *weapon)
{
    hands_should_intro_fn orig = (hands_should_intro_fn)g_tramp_should_intro;
    void *player = NULL;
    const void *wdecl = NULL;
    char wname[256] = "";
    int played_intro = 0;
    int mode = SH_INTRO_DEFAULT;
    int first_hit = 0;

    if (!g_intro_override_count || !hands || !weapon)
        return orig(hands, weapon);

    __try {
        player = *(void *const *)((const uint8_t *)hands + SH_HANDS_OWNER_OFF);
        wdecl = *(const void *const *)((const uint8_t *)weapon + 0x30u);
        played_intro = (*(const uint8_t *)((const uint8_t *)weapon + SH_WEAPON_PLAYED_INTRO_OFF) != 0) ? 1 : 0;
    } __except (av_only(GetExceptionCode())) {
        player = NULL;
        wdecl = NULL;
        played_intro = 0;
    }
    (void)weapon_decl_name(weapon, wname, sizeof wname);

    if (!sh_script_weapon_query_intro(player, weapon, wdecl, wname, played_intro, &mode, &first_hit))
        return orig(hands, weapon);

    if (mode == SH_INTRO_FORCE_OFF) {
        __try {
            uint8_t *flags = (uint8_t *)hands + SH_HANDS_FLAGS_INTRO_OFF;
            *flags = (uint8_t)(*flags & (uint8_t)~0x40u);
            *((uint8_t *)weapon + SH_WEAPON_PLAYED_INTRO_OFF) = 1u;
        } __except (av_only(GetExceptionCode())) {
            /* keep returning 0 */
        }
#ifdef SH_DIAG
        if (first_hit) {
            char msg[320];
            _snprintf_s(msg, sizeof msg, _TRUNCATE, "SCRIPTS: weapon intro FORCE_OFF applied (%s)", wname);
            backend_log(msg);
        }
#endif
        return 0u;
    }

    if (mode == SH_INTRO_FORCE_ON) {
        int has_intro_node = hands_subweb_has_intro_node(hands, weapon, wdecl);
        if (has_intro_node && first_hit) {
            __try {
                *((uint8_t *)weapon + SH_WEAPON_PLAYED_INTRO_OFF) = 0u;
            } __except (av_only(GetExceptionCode())) {
                /* proceed */
            }
        }
#ifdef SH_DIAG
        if (first_hit) {
            char msg[320];
            _snprintf_s(msg, sizeof msg, _TRUNCATE,
                        "SCRIPTS: weapon intro FORCE_ON applied (%s, has_intro_node=%d)",
                        wname, has_intro_node);
            backend_log(msg);
        }
#endif
        return has_intro_node ? 1u : 0u;
    }

    return orig(hands, weapon);
}

static void read_decl_name_ptr(const void *decl, char *out, size_t cap)
{
    const char *s = NULL;
    if (!out || !cap) return;
    out[0] = 0;
    if (!decl) return;
    __try {
        s = sh_script_reflect_name_of(decl);
        if (s && s[0]) strncpy_s(out, cap, s, _TRUNCATE);
    } __except (av_only(GetExceptionCode())) {
        out[0] = 0;
    }
}

static void detour_give_item_do_action(void *action, void *activator)
{
    give_item_do_action_fn orig = (give_item_do_action_fn)g_tramp_give_item_do_action;
    sh_node_prop_bag bag;
    int has_props = 0;
    int has_intro = 0, play_intro = 0;
    int has_ammo = 0, starting_ammo = -1;
    const void *wdecl = NULL;
    char wname[256] = "";
    void *ply = NULL;

    memset(&bag, 0, sizeof bag);
    if (action && sh_script_node_entity_props(action, &bag)) {
        has_props = bag.count > 0 ? 1 : 0;
        has_intro = sh_node_prop_get_bool(&bag, "play_pickup_animation", &play_intro);
        if (!has_intro) has_intro = sh_node_prop_get_bool(&bag, "play_intro", &play_intro);
        has_ammo = sh_node_prop_get_int(&bag, "starting_ammo", &starting_ammo);
    }

    if (has_props || has_intro || (has_ammo && starting_ammo >= 0)) {
        __try {
            wdecl = *(const void *const *)((const uint8_t *)action + SH_GIVE_ITEM_DECL_OFF);
        } __except (av_only(GetExceptionCode())) {
            wdecl = NULL;
        }
        read_decl_name_ptr(wdecl, wname, sizeof wname);
        if (activator && sh_script_api_kind(activator) == SH_SCRIPT_KIND_PLAYER) {
            ply = activator;
        }
    }

    if (has_intro && (wdecl || wname[0])) {
        sh_script_weapon_arm_intro(ply, wdecl, wname, play_intro ? SH_INTRO_FORCE_ON : SH_INTRO_FORCE_OFF);
#ifdef SH_DIAG
        {
            char msg[320];
            _snprintf_s(msg, sizeof msg, _TRUNCATE,
                        "SCRIPTS: give_item armed intro=%d (%s)", play_intro, wname);
            backend_log(msg);
        }
#endif
    }

    orig(action, activator);

    if (ply && wname[0]) {
        uint32_t psid = player_spawn_id(ply);
        sh_script_weapon_set_props(psid, wname, has_props ? &bag : NULL);
        if (has_ammo && starting_ammo >= 0) {
            (void)we_set_weapon_ammo_for(ply, wname, NULL, starting_ammo);
        }
    }
    sh_node_prop_bag_free(&bag);
}

static int scan_event_links_for_props(void *prop2, size_t list_off, sh_node_prop_bag *out_bag,
                                      int *has_intro, int *play_intro,
                                      int *has_ammo, int *starting_ammo, int *out_count)
{
    void *el = NULL;
    void **items = NULL;
    int count = 0, i;
    sh_node_prop_bag bag;

    if (out_count) *out_count = 0;
    if (!prop2) return 0;

    __try {
        el = *(void *const *)((const uint8_t *)prop2 + list_off);
        if (el) {
            items = *(void **const *)el;
            count = *(const int *)((const uint8_t *)el + 8u);
        }
    } __except (av_only(GetExceptionCode())) {
        el = NULL;
        items = NULL;
        count = 0;
    }

    if (out_count) *out_count = count;
    if (!items || count <= 0 || count >= 64) return 0;

    {
        const sh_script_engine *eng = sh_script_api_engine();
        for (i = 0; i < count; i++) {
            void *linked = NULL;
            __try { linked = items[i]; }
            __except (av_only(GetExceptionCode())) { linked = NULL; }
            if (!linked || (uintptr_t)linked < 0x10000u || ((uintptr_t)linked & 7u) != 0) continue;
            /* eventLinks holds idEventReceiver* (which inherit idManagedClass: objectNumber at +0x08).
             * Confirm linked is a live registered idEntity via spawn_id (+0x08) -> resolve == linked
             * before reading entity decls (+0x6D0) or uniqueId so non-idEntity receivers never fault. */
            if (!eng || !eng->spawn_id || !eng->resolve) continue;
            {
                uint32_t sid = eng->spawn_id(linked);
                if (sid == SH_SCRIPT_SPAWN_ID_NONE || eng->resolve(sid) != linked) continue;
            }
            memset(&bag, 0, sizeof bag);
            if (sh_script_node_entity_props(linked, &bag) && bag.count > 0) {
                int hi = sh_node_prop_get_bool(&bag, "play_pickup_animation", play_intro);
                if (!hi) hi = sh_node_prop_get_bool(&bag, "play_intro", play_intro);
                if (hi) *has_intro = 1;
                if (sh_node_prop_get_int(&bag, "starting_ammo", starting_ammo)) *has_ammo = 1;
                if (out_bag) {
                    (void)weap_prop_bag_copy_local(out_bag, &bag);
                }
                sh_node_prop_bag_free(&bag);
                return 1;
            }
            sh_node_prop_bag_free(&bag);
        }
    }
    return 0;
}

static int read_pickup_spawner_props(void *prop2, sh_node_prop_bag *out_bag, int *has_intro, int *play_intro,
                                     int *has_ammo, int *starting_ammo, int *out_n20, int *out_n28)
{
    sh_node_prop_bag bag;
    *has_intro = 0;
    *play_intro = 0;
    *has_ammo = 0;
    *starting_ammo = -1;
    if (out_n20) *out_n20 = 0;
    if (out_n28) *out_n28 = 0;
    if (out_bag) weap_prop_bag_free_local(out_bag);
    if (!prop2) return 0;

    if (scan_event_links_for_props(prop2, SH_ENTITY_EVENT_LINKS_OFF, out_bag, has_intro, play_intro,
                                   has_ammo, starting_ammo, out_n20)) {
        return 1;
    }
    if (scan_event_links_for_props(prop2, SH_ENTITY_EVENT_LINKS_OFF + 8u, out_bag, has_intro, play_intro,
                                   has_ammo, starting_ammo, out_n28)) {
        return 1;
    }

    {
        const sh_script_engine *eng = sh_script_api_engine();
        uint32_t psid = (eng && eng->spawn_id) ? eng->spawn_id(prop2) : SH_SCRIPT_SPAWN_ID_NONE;
        if (psid == SH_SCRIPT_SPAWN_ID_NONE || !eng->resolve || eng->resolve(psid) != prop2) return 0;
    }

    memset(&bag, 0, sizeof bag);
    if (sh_script_node_entity_props(prop2, &bag) && bag.count > 0) {
        int hi = sh_node_prop_get_bool(&bag, "play_pickup_animation", play_intro);
        if (!hi) hi = sh_node_prop_get_bool(&bag, "play_intro", play_intro);
        if (hi) *has_intro = 1;
        if (sh_node_prop_get_int(&bag, "starting_ammo", starting_ammo)) *has_ammo = 1;
        if (out_bag) {
            (void)weap_prop_bag_copy_local(out_bag, &bag);
        }
        sh_node_prop_bag_free(&bag);
        return 1;
    }
    sh_node_prop_bag_free(&bag);
    return 0;
}

static unsigned char detour_useable_item_give_inventory(void *comp, void *user, const void *item_entry)
{
    useable_item_give_fn orig = (useable_item_give_fn)g_tramp_useable_wep_give;
    void *prop2 = NULL;
    const void *wdecl = NULL;
    char wname[256] = "";
    sh_node_prop_bag bag;
    int has_props = 0;
    int has_intro = 0, play_intro = 0;
    int has_ammo = 0, starting_ammo = -1;
    int n20 = 0, n28 = 0;
    unsigned char ok;

    memset(&bag, 0, sizeof bag);

    if (comp && user && item_entry) {
        const sh_script_engine *eng = sh_script_api_engine();
        uint32_t owner_sid = 0;
        __try {
            owner_sid = *(const uint32_t *)((const uint8_t *)comp + 0x08u);
            prop2 = *(void *const *)((const uint8_t *)comp + SH_USEABLE_COMP_OWNER_PTR_OFF);
            wdecl = *(const void *const *)item_entry;
        } __except (av_only(GetExceptionCode())) {
            owner_sid = 0;
            prop2 = NULL;
            wdecl = NULL;
        }
        if (!prop2 && owner_sid && owner_sid != 0x1FFFFFEu && eng && eng->resolve) {
            prop2 = eng->resolve(owner_sid);
        }
        read_decl_name_ptr(wdecl, wname, sizeof wname);
        if (prop2 && wdecl &&
            read_pickup_spawner_props(prop2, &bag, &has_intro, &play_intro, &has_ammo, &starting_ammo, &n20, &n28)) {
            has_props = bag.count > 0 ? 1 : 0;
            if (has_intro && (wdecl || wname[0])) {
                sh_script_weapon_arm_intro(user, wdecl, wname,
                                           play_intro ? SH_INTRO_FORCE_ON : SH_INTRO_FORCE_OFF);
            }
        }
#ifdef SH_DIAG
        if (has_props || has_intro || has_ammo || (wname[0] && strstr(wname, "weapon/"))) {
            char msg[384];
            _snprintf_s(msg, sizeof msg, _TRUNCATE,
                        "SCRIPTS: pickup give_inv sid=0x%x prop2=%p n20=%d n28=%d props=%zu has_intro=%d play=%d (%s)",
                        (unsigned)owner_sid, prop2, n20, n28, bag.count, has_intro, play_intro, wname);
            backend_log(msg);
        }
#endif
    }

    ok = orig(comp, user, item_entry);

    if (!ok && has_intro) {
        sh_script_weapon_cancel_intro(user, wdecl, wname);
    } else if (ok && user && wname[0]) {
        uint32_t usid = player_spawn_id(user);
        sh_script_weapon_set_props(usid, wname, has_props ? &bag : NULL);
        if (has_ammo && starting_ammo >= 0) {
            (void)we_set_weapon_ammo_for(user, wname, NULL, starting_ammo);
        }
    }
    weap_prop_bag_free_local(&bag);
    return ok;
}

void sh_script_weapon_play_begin(void)
{
    sh_script_weapon_clear_intro_overrides();
    sh_script_weapon_clear_props();
    if (g_intro_hooks_attempted) return;
    g_intro_hooks_attempted = 1;

    if (g_fn_should_intro) {
        g_tramp_should_intro = hook_prepare_rip_cmp32((void *)g_fn_should_intro,
                                                      (void *)detour_should_play_intro_bringup,
                                                      SH_WEAP_SHOULD_INTRO_STOLEN,
                                                      SH_WEAP_SHOULD_INTRO_CMP_OFF);
        if (g_tramp_should_intro && hook_commit(g_tramp_should_intro) == B2_PATCH_OK) {
            backend_log("SCRIPTS: weapon ShouldPlayIntroBringup hook installed");
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "SCRIPTS: weapon ShouldPlayIntroBringup hook failed (%s)", hook_last_failure());
            backend_log(msg);
            if (g_tramp_should_intro) {
                hook_unpatch(g_tramp_should_intro);
                g_tramp_should_intro = NULL;
            }
        }
    }
    if (g_fn_give_item_do_action) {
        g_tramp_give_item_do_action = hook_prepare((void *)g_fn_give_item_do_action,
                                                   (void *)detour_give_item_do_action,
                                                   SH_WEAP_GIVE_ITEM_STOLEN);
        if (g_tramp_give_item_do_action && hook_commit(g_tramp_give_item_do_action) == B2_PATCH_OK) {
            backend_log("SCRIPTS: weapon GiveItem::DoAction hook installed");
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "SCRIPTS: weapon GiveItem::DoAction hook failed (%s)", hook_last_failure());
            backend_log(msg);
            if (g_tramp_give_item_do_action) {
                hook_unpatch(g_tramp_give_item_do_action);
                g_tramp_give_item_do_action = NULL;
            }
        }
    }
    if (g_fn_useable_item_give) {
        g_tramp_useable_wep_give = hook_prepare((void *)g_fn_useable_item_give,
                                                (void *)detour_useable_item_give_inventory,
                                                SH_WEAP_USEABLE_GIVE_STOLEN);
        if (g_tramp_useable_wep_give && hook_commit(g_tramp_useable_wep_give) == B2_PATCH_OK) {
            backend_log("SCRIPTS: weapon UseableItemComponent::GiveInventoryItem hook installed");
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "SCRIPTS: weapon UseableItemComponent::GiveInventoryItem hook failed (%s)", hook_last_failure());
            backend_log(msg);
            if (g_tramp_useable_wep_give) {
                hook_unpatch(g_tramp_useable_wep_give);
                g_tramp_useable_wep_give = NULL;
            }
        }
    }
}

static void want_select_hook(void)
{
    if (g_select_hooked || !g_fn_select) return;
    g_tramp_select = hook_prepare((void *)g_fn_select, (void *)detour_select_weapon, SH_WEAP_SELECT_STOLEN);
    if (g_tramp_select && hook_commit(g_tramp_select) == B2_PATCH_OK) {
        g_select_hooked = 1;
        backend_log("SCRIPTS: weapon select/deploy/holster hook installed");
    } else if (g_tramp_select) {
        hook_unpatch(g_tramp_select);
        g_tramp_select = NULL;
    }
}

static void want_fire_hook(void)
{
    if (g_fire_hooked || !g_fn_init_for_fire) return;
    g_tramp_init_for_fire = hook_prepare((void *)g_fn_init_for_fire, (void *)detour_init_for_fire,
                                         SH_WEAP_INIT_FOR_FIRE_STOLEN);
    if (g_tramp_init_for_fire && hook_commit(g_tramp_init_for_fire) == B2_PATCH_OK) {
        g_fire_hooked = 1;
        backend_log("SCRIPTS: weapon InitForFire hook installed");
    } else if (g_tramp_init_for_fire) {
        hook_unpatch(g_tramp_init_for_fire);
        g_tramp_init_for_fire = NULL;
    }
}

static const sh_script_weapon_engine k_weap_engine = {
    we_active_weapon,
    we_give_weapon,
    we_select_weapon,
    we_hands_play_action,
    we_hands_clear_action,
    we_hands_state,
    we_weapon_set_submesh,
    we_weapon_ammo,
    we_set_weapon_ammo,
    we_swap_weapon_variant,
    we_weapon_muzzle_pos,
    we_weapon_state,
    we_remove_weapon,
    we_has_weapon,
    we_weapons,
    we_set_weapon_ammo_for,
    we_has_perk,
    we_perk_active,
    we_weapon_spin_impulse
};

int sh_script_weapon_install(const uint8_t *module_base)
{
    sig_result r;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_SELECT_WEAPON], &r) == SIG_OK)
        g_fn_select = (select_weap_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_INIT_FOR_FIRE], &r) == SIG_OK)
        g_fn_init_for_fire = (init_for_fire_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_SET_PENDING_ACTION], &r) == SIG_OK)
        g_fn_hands_set_action = (hands_set_action_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_PLAY_CUSTOM_ANIM], &r) == SIG_OK)
        g_fn_hands_play_custom = (hands_play_custom_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_CLEAR_PENDING_ACTION], &r) == SIG_OK)
        g_fn_hands_clear_action = (hands_clear_action_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_GET_STATE], &r) == SIG_OK)
        g_fn_hands_get_state = (hands_get_state_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_SELECT_WEAPON], &r) == SIG_OK)
        g_fn_hands_select_weapon = (hands_select_weapon_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_SHOW_HIDE_ITEM_MESH], &r) == SIG_OK)
        g_fn_hands_show_hide_mesh = (hands_show_hide_mesh_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_MODEL_GET_MESH_INDEX], &r) == SIG_OK)
        g_fn_model_get_mesh_index = (model_get_mesh_index_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_ITEM_GET_MUZZLE_POS], &r) == SIG_OK)
        g_fn_hands_item_muzzle = (hands_item_muzzle_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_WEB_CHANGE_STATE], &r) == SIG_OK)
        g_fn_hands_web_change = (hands_web_change_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_INVENTORY_FIND_BY_DECL], &r) == SIG_OK)
        g_fn_inv_find_by_decl = (inv_find_by_decl_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_INVENTORY_GET_ITEM], &r) == SIG_OK)
        g_fn_inv_get_item = (inv_get_item_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_WEAPON_GET_AMMO_ITEM], &r) == SIG_OK)
        g_fn_wep_get_ammo_item = (wep_get_ammo_item_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_PLAYER_GET_ZOOM_FRACTION], &r) == SIG_OK)
        g_fn_player_get_zoom_frac = (player_get_zoom_frac_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_PLAYER_CLEAR_ZOOM], &r) == SIG_OK)
        g_fn_player_clear_zoom = (player_clear_zoom_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_SHOULD_PLAY_INTRO], &r) == SIG_OK)
        g_fn_should_intro = (hands_should_intro_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_GIVE_ITEM_DO_ACTION], &r) == SIG_OK)
        g_fn_give_item_do_action = (give_item_do_action_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_USEABLE_ITEM_GIVE_INV], &r) == SIG_OK)
        g_fn_useable_item_give = (useable_item_give_fn)r.addr;

    sh_script_weapon_set_engine(&k_weap_engine);
    sh_script_weapon_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_DEPLOY, want_select_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_HOLSTER, want_select_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_FIRE, want_fire_hook);
    return (g_fn_select && g_fn_init_for_fire) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
