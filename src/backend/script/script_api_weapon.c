/* script_api_weapon.c -- Scripted Weapon (SWEP) hooks, 1P idHands action/anim
 * hooks, ammo reflection, named submesh show/hide, muzzle pose, and weapon
 * variant/mod swap. Pure half builds standalone under SH_SCRIPT_PURE. */
#include <ctype.h>
#include <windows.h>
#include <math.h>
#include <limits.h>
#include <float.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_weapon.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../entity.h"
#include "script_api_camera.h"
#include "script_api_player.h"
#include "../hook.h"
#include <intrin.h>
#include "../modserve.h"
#include "script_api_bind.h"
#include "script_api_reflect.h"
#include "script_node.h"
#endif

static int cook_scalar(const char *expression)
{
    const char *target = "grenadeCookScale";
    size_t len = strlen(target);
    if (!expression) return 0;
    for (const char *p = expression; *p; ++p) {
        if (*p != target[0] || strncmp(p, target, len)) continue;
        int left = p == expression ? 0 : (unsigned char)p[-1];
        int right = (unsigned char)p[len];
        if (!isalnum(left) && left != '_' && !isalnum(right) && right != '_') return 1;
    }
    return 0;
}

/* Retain valid engine-selected models. Otherwise time the leaf whose blend
 * actually consumes grenadeCookScale. A web without that scalar has no cook
 * duration; a malformed/ambiguous declaration retains native diagnostics. */
int sh_weapon_cook_model(const sh_cook_model *models, int count, short requested)
{
    int fallback = -1;
    if (count < 0 || (count && !models)) return -2;
    for (int i = 0; i < count; ++i)
        if (models[i].index == requested) return requested;
    for (int i = 0; i < count; ++i) {
        if (models[i].index < 0 || !models[i].equation) return -2;
        if (cook_scalar(models[i].equation)) {
            if (fallback >= 0 || models[i].num_aliases != 1) return -2;
            fallback = models[i].index;
        }
    }
    return fallback;
}

static const sh_script_weapon_engine *g_we;
static int g_weap_registered;

typedef struct hidden_weapon_tracers {
    struct hidden_weapon_tracers *next;
    char name[1];
} hidden_weapon_tracers;

static hidden_weapon_tracers *g_hidden_tracers;
static SRWLOCK g_tracer_lock = SRWLOCK_INIT;
static volatile LONG g_hidden_tracer_count;
static __declspec(thread) const void *g_hidden_tracer_model;
#ifdef SH_DIAG
static volatile LONG g_logged_tracer_hide;
#endif

int sh_weapon_first_person_tracer_owner(const void *manager, const void *weapon,
                                       const void *local_player, const void *first_person_player)
{
    return local_player && local_player == first_person_player && weapon &&
           (const uint8_t *)weapon + SH_WEAP_TRACER_MANAGER_OFF == manager;
}

const void *sh_weapon_tracer_scope(const void *hidden_model)
{
    const void *previous = g_hidden_tracer_model;
    g_hidden_tracer_model = hidden_model;
    return previous;
}

int sh_weapon_submit_tracer_model(const void *model)
{
    return !g_hidden_tracer_model || g_hidden_tracer_model != model;
}

int sh_weapon_set_tracer_visibility(const char *name, int visible)
{
    hidden_weapon_tracers **link, *entry;
    int ok = 1;
    if (!name || !*name) return 0;
    AcquireSRWLockExclusive(&g_tracer_lock);
    link = &g_hidden_tracers;
    while (*link && _stricmp((*link)->name, name)) link = &(*link)->next;
    entry = *link;
    if (entry && visible) {
        *link = entry->next;
        free(entry);
        InterlockedDecrement(&g_hidden_tracer_count);
    } else if (!entry && !visible) {
        size_t n = strlen(name) + 1;
        entry = malloc(sizeof *entry + n);
        if (entry) {
            memcpy(entry->name, name, n);
            entry->next = NULL;
            *link = entry;
            InterlockedIncrement(&g_hidden_tracer_count);
        } else ok = 0;
    }
    ReleaseSRWLockExclusive(&g_tracer_lock);
    return ok;
}

int sh_weapon_hides_tracers(const char *name)
{
    hidden_weapon_tracers *entry;
    int hide;
    if (!name) return 0;
    AcquireSRWLockShared(&g_tracer_lock);
    entry = g_hidden_tracers;
    while (entry && _stricmp(entry->name, name)) entry = entry->next;
    hide = entry != NULL;
    ReleaseSRWLockShared(&g_tracer_lock);
    return hide;
}

void sh_weapon_clear_tracer_visibility(const char *salt)
{
    hidden_weapon_tracers **link, *entry;
    size_t n = salt ? strlen(salt) : 0;
    AcquireSRWLockExclusive(&g_tracer_lock);
    link = &g_hidden_tracers;
    while ((entry = *link) != NULL) {
        if (salt && (strncmp(entry->name, "mods/", 5) ||
                _strnicmp(entry->name + 5, salt, n) || entry->name[5 + n] != '/')) {
            link = &entry->next;
        } else {
            *link = entry->next;
            free(entry);
            InterlockedDecrement(&g_hidden_tracer_count);
        }
    }
    ReleaseSRWLockExclusive(&g_tracer_lock);
}

#ifndef SH_SCRIPT_PURE
static int want_tracer_hooks(void);
#endif

static int l_set_first_person_weapon_tracers(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "set_first_person_weapon_tracers", 0, NULL);
    int visible;
    if (!lua_isboolean(L, 2)) return sh_script_refuse(L, "set_first_person_weapon_tracers needs true or false");
    visible = lua_toboolean(L, 2);
#ifndef SH_SCRIPT_PURE
    if (!visible && !want_tracer_hooks()) { lua_pushboolean(L, 0); return 1; }
#endif
    lua_pushboolean(L, sh_weapon_set_tracer_visibility(name, visible));
    return 1;
}

typedef struct spread_response {
    struct spread_response *next;
    float crouch_range;
    int crouch_ticks;
    float movement_rate, movement_threshold;
    char name[1];
} spread_response;

typedef struct motion_spread_player {
    struct motion_spread_player *next;
    void *player;
    const void *weapon;
    const spread_response *profile;
    uint32_t spawn_id;
    int mode, tick, shots, moving, zoomed;
    float fraction;
} motion_spread_player;

static motion_spread_player *g_motion_spread_players;
static volatile LONG g_motion_profile_count;

static void forget_motion_players(const spread_response *profile)
{
    motion_spread_player **link = &g_motion_spread_players;
    while (*link) {
        motion_spread_player *record = *link;
        if (profile && record->profile != profile) link = &record->next;
        else {
            *link = record->next;
            free(record);
        }
    }
}

static spread_response *g_spread_responses;
static SRWLOCK g_spread_lock = SRWLOCK_INIT;
static volatile LONG g_spread_count;

static spread_response *find_spread_response(const char *name)
{
    spread_response *row;
    for (row = g_spread_responses; row; row = row->next)
        if (!_stricmp(row->name, name)) return row;
    return NULL;
}

static void clear_spread_responses(const char *salt)
{
    size_t n = salt ? strlen(salt) : 0;
    spread_response **slot = &g_spread_responses;
    AcquireSRWLockExclusive(&g_spread_lock);
    while (*slot) {
        spread_response *row = *slot;
        if (salt && (strncmp(row->name, "mods/", 5) || _strnicmp(row->name + 5, salt, n) ||
                     row->name[n + 5] != '/')) {
            slot = &row->next;
            continue;
        }
        *slot = row->next;
        if (row->movement_rate > 0) InterlockedDecrement(&g_motion_profile_count);
        forget_motion_players(row);
        free(row);
        InterlockedDecrement(&g_spread_count);
    }
    ReleaseSRWLockExclusive(&g_spread_lock);
}

#ifndef SH_SCRIPT_PURE
static int want_spread_hook(void);
static int want_motion_spread_hook(void);
#endif

static int l_set_weapon_spread_response(lua_State *L)
{
    const char *name = sh_script_check_name(L, 1, "set_weapon_spread_response", 0, NULL);
    double range = luaL_checknumber(L, 2);
    lua_Integer ticks = luaL_checkinteger(L, 3);
    double move_rate = luaL_optnumber(L, 4, 0), threshold = luaL_optnumber(L, 5, 0);
    spread_response *row;
    if (lua_isnoneornil(L, 4) != lua_isnoneornil(L, 5) || !isfinite(move_rate) || move_rate < 0 ||
        move_rate > FLT_MAX || !isfinite(threshold) || threshold < 0 || threshold > FLT_MAX)
        return luaL_error(L, "Invalid movement spread rate or threshold");
    if (!isfinite(range) || range < 0 || range > FLT_MAX || ticks < 0 || ticks > INT_MAX)
        return luaL_error(L, "Invalid crouch spread range or recovery duration");
#ifndef SH_SCRIPT_PURE
    if (!want_spread_hook() || (move_rate > 0 && !want_motion_spread_hook())) {
        lua_pushboolean(L, 0);
        return 1;
    }
#endif
    AcquireSRWLockExclusive(&g_spread_lock);
    row = find_spread_response(name);
    if (!row) {
        size_t n = strlen(name) + 1;
        row = malloc(sizeof *row + n);
        if (!row) {
            ReleaseSRWLockExclusive(&g_spread_lock);
            lua_pushboolean(L, 0);
            return 1;
        }
        row->movement_rate = 0;
        memcpy(row->name, name, n);
        row->next = g_spread_responses;
        g_spread_responses = row;
        InterlockedIncrement(&g_spread_count);
    }
    if ((row->movement_rate > 0) != (move_rate > 0)) {
        if (move_rate > 0) InterlockedIncrement(&g_motion_profile_count);
        else { InterlockedDecrement(&g_motion_profile_count); forget_motion_players(row); }
    }
    row->movement_rate = (float)move_rate;
    row->movement_threshold = (float)threshold;
    row->crouch_range = (float)range;
    row->crouch_ticks = (int)ticks;
    ReleaseSRWLockExclusive(&g_spread_lock);
    lua_pushboolean(L, 1);
    return 1;
}

float sh_weapon_motion_step(float prior, int ticks, int return_ticks, float rate, float threshold,
                            float speed_ratio, int moving, int ground, int full_zoom, int shots, float shot_fraction)
{
    float value = prior;
    if (ticks > 0) {
        if (ground && moving && !full_zoom && speed_ratio > threshold)
            value += rate * speed_ratio * (ticks / 960.0f);
        else
            value -= return_ticks > 0 ? (float)ticks / return_ticks : 1.0f;
    }
    value = fminf(1, fmaxf(0, value));
    if (!full_zoom && shots > 0) value = fminf(1, value + shots * shot_fraction);
    return value;
}

void sh_weapon_spread_return(sh_weapon_spread_curve *kick, float full_range, int full_ticks)
{
    double fraction;
    int ticks;
    if (kick->to != 0 || kick->from <= 0 || full_range <= 0 || full_ticks < 0) return;
    fraction = fmin(1.0, kick->from / full_range);
    ticks = (int)floor(full_ticks * fraction + 0.5);
    if (kick->duration == ticks) return;
    kick->duration = ticks;
    kick->inverse = ticks ? 1.0f / ticks : 0;
    kick->sample = kick->start == INT_MIN ? INT_MAX : kick->start - 1;
}

float sh_weapon_spread_value(float result, float base, float kick, float pose_min,
                            float standing_range, float pose_range)
{
    float raw = base + kick;
    float extra;
    if (result == 0 || raw <= 0 || standing_range <= 0 || pose_range < 0) return result;
    extra = fminf(1.0f, fmaxf(0, raw - pose_min) / standing_range) * pose_range;
    return result * ((pose_min + extra) / raw);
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
        (req->hold_state || _stricmp(req->state, "idle") != 0)) {
        update_pending_idle_return(sid, req->subweb, req->hold_state ? NULL : req->state);
    }
    return 1;
}

typedef struct weap_parm_override {
    void  *player;
    int    slot;
    char   parm_name[64];
    float  v[4];
} weap_parm_override;

#define WEAP_PARM_OVERRIDE_MAX 64
static weap_parm_override g_weap_parm_overrides[WEAP_PARM_OVERRIDE_MAX];
static int                g_weap_parm_override_count;
static SRWLOCK            g_weap_parm_lock = SRWLOCK_INIT;
static volatile LONG      g_weap_parm_active;

static void clear_weapon_parm_overrides(void)
{
    AcquireSRWLockExclusive(&g_weap_parm_lock);
    g_weap_parm_override_count = 0;
    InterlockedExchange(&g_weap_parm_active, 0);
    ReleaseSRWLockExclusive(&g_weap_parm_lock);
}

static void record_weapon_parm_override(void *player, int slot, const char *parm_name, const float v[4])
{
    int i;
    if (!player || !parm_name || !parm_name[0] || !v) return;
    AcquireSRWLockExclusive(&g_weap_parm_lock);
    for (i = 0; i < g_weap_parm_override_count; i++) {
        if (g_weap_parm_overrides[i].player == player &&
            g_weap_parm_overrides[i].slot == slot &&
            !_stricmp(g_weap_parm_overrides[i].parm_name, parm_name)) {
            memcpy(g_weap_parm_overrides[i].v, v, sizeof g_weap_parm_overrides[i].v);
            ReleaseSRWLockExclusive(&g_weap_parm_lock);
            return;
        }
    }
    if (g_weap_parm_override_count < WEAP_PARM_OVERRIDE_MAX) {
        weap_parm_override *row = &g_weap_parm_overrides[g_weap_parm_override_count++];
        row->player = player;
        row->slot = slot;
        strncpy_s(row->parm_name, sizeof row->parm_name, parm_name, _TRUNCATE);
        memcpy(row->v, v, sizeof row->v);
        InterlockedExchange(&g_weap_parm_active, g_weap_parm_override_count);
    }
    ReleaseSRWLockExclusive(&g_weap_parm_lock);
}

void sh_script_weapon_reset(void)
{
    sh_weapon_clear_tracer_visibility(NULL);
    clear_spread_responses(NULL);
    clear_weapon_parm_overrides();
    const sh_script_engine *e = sh_script_api_engine();
    int i;
#ifdef SH_DIAG
    InterlockedExchange(&g_logged_tracer_hide, 0);
#endif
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

/* CanZoom accepts the idle and charge-idle families but omits the continuous
 * shoot family. Preserve its hide, weapon-change, reload and mod-change gates. */
int sh_weapon_loop_zoom_allowed(const uint8_t *flags, int dest_state, const char *node,
                                const char *decl_name, int looping, int blended, const char *zoom_state)
{
    if (!flags || !node || !decl_name || strncmp(decl_name, "mods/", 5) != 0 ||
        !looping || !blended || !zoom_state || zoom_state[0] != '\0')
        return 0;
    if (dest_state == 7 || (flags[3] & 0x11) != 0x10 ||
        (flags[3] & 0x0c) == 0x04 || (flags[5] & 0x18) == 0x08 ||
        (flags[0] & 2) || (flags[2] & 7))
        return 0;
    return !strcmp(node, "shootstate") || !strcmp(node, "shootstate_into") ||
           !strcmp(node, "shootstate_recovery");
}

/* Preserve the position seen by the camera when the callback arrives between ticks. */
static void retime_zoom_track(sh_zoom_track *t, int now, int duration)
{
    const int64_t elapsed = (int64_t)now - t->start;
    if (t->duration <= 0 || duration == t->duration || elapsed >= t->duration) return;
    if (duration == 0) {
        t->from = t->to;
        t->value = t->to;
    } else if (elapsed > 0) {
        const double fraction = (double)elapsed / t->duration;
        const int64_t new_start = (int64_t)now - (int64_t)(fraction * duration + 0.5);
        if (new_start < INT_MIN) return;
        t->start = (int)new_start;
    }
    t->duration = duration;
    t->inverse = duration ? 1.0f / duration : 0.0f;
    t->sampled = ~now;
}

int sh_weapon_retime_zoom(sh_zoom_track *fov, sh_zoom_track *blend, int now,
                          int enter_ms, int exit_ms)
{
    int ms, duration;
    double ticks;
    if (!fov || !blend || enter_ms < 0 || exit_ms < 0 ||
        !isfinite(blend->from) || blend->from < 0.0f || blend->from > 1.0f ||
        (blend->to != 0.0f && blend->to != 1.0f) || blend->from == blend->to) return 0;
    ms = blend->to == 1.0f ? enter_ms : exit_ms;
    /* zoomFov and zoomBlend store idTypesafeTime<int, gameTimeUnique_t, 960>. */
    ticks = ms * (960.0 / 1000.0) * fabs(blend->to - blend->from);
    if (ticks > INT_MAX - 0.5) return 0;
    duration = (int)(ticks + 0.5);
    retime_zoom_track(fov, now, duration);
    retime_zoom_track(blend, now, duration);
    return 1;
}

static int l_retime_weapon_zoom(lua_State *L)
{
    void *ply = check_player_weap(L, 1, "retime_weapon_zoom");
    lua_Integer enter_ms = luaL_checkinteger(L, 2);
    lua_Integer exit_ms = luaL_checkinteger(L, 3);
    luaL_argcheck(L, enter_ms >= 0 && enter_ms <= INT_MAX, 2, "expected nonnegative milliseconds");
    luaL_argcheck(L, exit_ms >= 0 && exit_ms <= INT_MAX, 3, "expected nonnegative milliseconds");
    lua_pushboolean(L, ply && g_we && g_we->retime_weapon_zoom &&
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
        if (!lua_isnoneornil(L, 4)) slot = parse_hands_slot(L, 4, "weapon_set_render_parm", 1);
    } else if (lua_isnumber(L, 3)) {
        v[0] = (float)sh_script_api_check_number(L, 3, "weapon_set_render_parm", "r");
        v[1] = lua_isnoneornil(L, 4) ? v[0] : (float)sh_script_api_check_number(L, 4, "weapon_set_render_parm", "g");
        v[2] = lua_isnoneornil(L, 5) ? v[0] : (float)sh_script_api_check_number(L, 5, "weapon_set_render_parm", "b");
        v[3] = lua_isnoneornil(L, 6) ? 1.0f : (float)sh_script_api_check_number(L, 6, "weapon_set_render_parm", "a");
        if (!lua_isnoneornil(L, 7)) slot = parse_hands_slot(L, 7, "weapon_set_render_parm", 1);
    } else {
        sh_script_refuse(L, "\"weapon_set_render_parm\" needs numbers or a {x,y,z,w} table");
    }

    if (ply && parm && parm[0] && g_we && g_we->weapon_set_render_parm) {
        ok = g_we->weapon_set_render_parm(ply, slot, parm, v);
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
    sh_script_api_add_mod_closer(sh_weapon_clear_tracer_visibility);
    sh_script_api_add_mod_closer(clear_spread_responses);
    sh_script_api_add_ticker(sh_script_weapon_tick);
}

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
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

typedef struct {
    void *clip;
    void *reserve;
    const void *ammo;
    int capacity;
} weapon_magazine_items;

/* The ammo item the weapon holds for a fire mode (0 or 1), or NULL. The caller guards the read. */
static void *weapon_ammo_item(void *weapon, int fire_mode)
{
    typedef void *(*get_ammo_fn)(void *, int);
    void **vt = weapon ? *(void ***)weapon : NULL;
    get_ammo_fn fn = vt ? (get_ammo_fn)vt[SH_WEAPON_VT_AMMO_ITEM / sizeof(void *)] : NULL;
    return fn ? fn(weapon, fire_mode) : NULL;
}

static int magazine_items(void *weapon, void *inventory, int mode, sh_weapon_find_item_fn find_item,
                          sh_weapon_clip_size_fn clip_size, weapon_magazine_items *out)
{
    if (!weapon || !inventory || !find_item || !clip_size) return 0;
    __try {
        const uint8_t *w = (const uint8_t *)weapon;
        const uint8_t *base = *(const uint8_t *const *)(w + 0x30u), *decl;
        if (mode == -1) mode = *(const int *)(w + SH_WEAPON_FIRE_MODE_OFF);
        if (!base || mode < 0 || mode > 1) return 0;
        decl = *(const uint8_t *const *)(w + 0x1898u + (size_t)mode * 400u);
        if (!decl) decl = mode == 1 ? *(const uint8_t *const *)(base + 0x480u) : base;
        if (!decl || decl[0x4B9u]) return 0;
        out->clip = weapon_ammo_item(weapon, mode);
        if (!out->clip || ammo_item_shared_pool(out->clip)) return 0;
        out->ammo = *(const void *const *)((const uint8_t *)out->clip + 0x30u);
        if (!out->ammo) return 0;
        out->reserve = find_item(inventory, out->ammo);
        if (out->reserve == out->clip) return 0;
        out->capacity = clip_size(weapon, mode);
        return out->capacity > 0;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

/* The weapon component has one 24-byte runtime primary itemData and an optional
 * list of 24-byte authoring records. Their count/rand/force layouts differ. */
int sh_weapon_pickup_alternate(const void *component, void *equipped, void *inventory,
                               sh_weapon_find_item_fn find_item, sh_weapon_clip_size_fn clip_size,
                               sh_weapon_authored_pair_fn same_mod, sh_weapon_pickup_entry *out)
{
    weapon_magazine_items mag;
    const uint8_t *self = (const uint8_t *)component;
    if (!self || !equipped || !inventory || !same_mod || !out) return 0;
    __try {
        const uint8_t *data = *(const uint8_t *const *)(self + 0x118);
        const uint8_t *alternate;
        const void *primary = *(const void *const *)(self + SH_USEABLE_COMP_DECL_OFF);
        if (!data || !primary || *(const int *)(self + 0x38) <= 0 ||
            primary != *(const void *const *)((const uint8_t *)equipped + 0x30) ||
            *(const int *)(data + 0x128) != 1) return 0;
        alternate = *(const uint8_t *const *)(data + 0x120);
        if (!alternate || *(const int *)(alternate + 8) <= 0 ||
            !magazine_items(equipped, inventory, -1, find_item, clip_size, &mag) ||
            mag.ammo != *(const void *const *)alternate || !same_mod(primary, mag.ammo)) return 0;
        memset(out, 0, sizeof *out);
        out->decl = mag.ammo;
        out->count = *(const int *)(alternate + 8);
        out->rand_count = *(const int *)(alternate + 12);
        out->force_count = alternate[16];
        return 1;
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
}

/* The two native queries only read the 0x130-byte component. Keeping owner,
 * delay, enabled state and restrictions intact lets each original gate decide
 * eligibility for the alternate stack using its native inventory rules. */
unsigned char sh_weapon_pickup_gate(void *component, void *actor, const sh_weapon_pickup_entry *entry,
                                    sh_weapon_pickup_gate_fn original)
{
    void *view[0x130 / sizeof(void *)];
    if (!entry) return original(component, actor);
    memcpy(view, component, sizeof view);
    memcpy((uint8_t *)view + SH_USEABLE_COMP_DECL_OFF, entry, sizeof *entry);
    return original(view, actor);
}

void sh_weapon_finish_acquisition(void *before, void *weapon, void *inventory,
                                  sh_weapon_find_item_fn find_item, sh_weapon_clip_size_fn clip_size)
{
    int pass;
    void *first = NULL;
    if (before || !weapon) return;
    __try {
        int selected = *(const int *)((const uint8_t *)weapon + SH_WEAPON_FIRE_MODE_OFF) == 1 ? 1 : 0;
        for (pass = 0; pass < 2; pass++) {
            int mode = selected ^ pass;
            weapon_magazine_items mag;
            int loaded;
            if (!magazine_items(weapon, inventory, mode, find_item, clip_size, &mag) || mag.clip == first) continue;
            first = mag.clip;
            if (ammo_item_read(mag.clip, &loaded, NULL) && loaded > mag.capacity) {
                (void)ammo_item_set_count(mag.clip, mag.capacity);
            }
        }
    } __except (av_only(GetExceptionCode())) {
        /* The pickup may have lost its inventory item. */
    }
}

typedef struct {
    weapon_magazine_items mag;
    int loaded, reserve;
} reload_snapshot;

static int reload_counts(void *weapon, int mode, void *inventory, sh_weapon_find_item_fn find_item,
                         sh_weapon_clip_size_fn clip_size, reload_snapshot *out)
{
    return magazine_items(weapon, inventory, mode, find_item, clip_size, &out->mag) &&
           ammo_item_read(out->mag.clip, &out->loaded, NULL) &&
           ammo_item_read(out->mag.reserve, &out->reserve, NULL);
}

void *sh_weapon_empty_magazine_reserve(void *weapon, void *inventory, sh_weapon_find_item_fn find_item,
                                     sh_weapon_clip_size_fn clip_size, sh_weapon_authored_pair_fn authored_pair)
{
    reload_snapshot counts;
    if (authored_pair && reload_counts(weapon, -1, inventory, find_item, clip_size, &counts) &&
        counts.loaded == 0 && counts.reserve > 0 &&
        authored_pair(*(const void *const *)((const uint8_t *)weapon + 0x30u), counts.mag.ammo))
        return counts.mag.reserve;
    return NULL;
}

void sh_weapon_reload_for_mode(void *weapon, int mode, void *inventory, sh_weapon_reload_fn original,
                              sh_weapon_find_item_fn find_item, sh_weapon_clip_size_fn clip_size,
                              sh_weapon_reload_amount_fn reload_amount, sh_weapon_authored_pair_fn authored_pair)
{
    typedef void (*add_fn)(void *, int, unsigned char);
    reload_snapshot before, after;
    int rounds = 0;
    const int *states = NULL;
    if (!original) return;
    __try {
        if (weapon && inventory && mode >= 0 && mode <= 1 && reload_amount && authored_pair) {
            states = (const int *)((const uint8_t *)weapon + SH_WEAPON_RELOAD_STATES_OFF);
            if (states[mode] == 3 && reload_counts(weapon, mode, inventory, find_item, clip_size, &before) &&
                before.reserve > 0 && before.loaded >= 0 && before.loaded < before.mag.capacity &&
                authored_pair(*(void *const *)((const uint8_t *)weapon + 0x30u), before.mag.ammo)) {
                int limit = reload_amount(weapon);
                rounds = before.mag.capacity - before.loaded;
                if (before.reserve < rounds) rounds = before.reserve;
                if (limit >= 0 && limit < rounds) rounds = limit;
            }
        }
    } __except (av_only(GetExceptionCode())) { rounds = 0; }

    original(weapon, mode, inventory);
    if (!rounds) return;
    __try {
        add_fn credit, debit;
        int actual, accepted, remaining;
        if (states[mode] != 0 || !reload_counts(weapon, mode, inventory, find_item, clip_size, &after) ||
            after.mag.clip != before.mag.clip || after.mag.reserve != before.mag.reserve ||
            after.mag.ammo != before.mag.ammo || after.mag.capacity != before.mag.capacity ||
            after.loaded != before.loaded || after.reserve != before.reserve) return;

        credit = (add_fn)(*(void ***)after.mag.clip)[0xA0u / sizeof(void *)];
        debit = (add_fn)(*(void ***)after.mag.reserve)[0xA0u / sizeof(void *)];
        if (!credit || !debit) return;
        /* Same AddCount operation as LoadAmmoForFireMode. A clip's own clamp
         * can accept fewer rounds than its effective capacity would permit. */
        credit(after.mag.clip, rounds, 1);
        if (!ammo_item_read(after.mag.clip, &actual, NULL) || actual <= after.loaded || actual > after.loaded + rounds)
            return;
        accepted = actual - after.loaded;
        debit(after.mag.reserve, -accepted, 1);
        if (ammo_item_read(after.mag.reserve, &remaining, NULL) &&
            remaining > after.reserve - accepted && remaining <= after.reserve) {
            credit(after.mag.clip, (after.reserve - remaining) - accepted, 1);
        }
    } __except (av_only(GetExceptionCode())) { /* A native item became unavailable. */ }
}

/* =================================================== weapon wheel & clip max pure rules */

int sh_weapon_wheel_alloc_slot(const sh_wheel_slot *slots, int *num_weapons, const void *weapon_decl)
{
    int n, page0_end, i;
    if (!slots || !num_weapons || !weapon_decl) return -1;
    n = *num_weapons;
    if (n < 0) n = 0;
    if (n > SH_HUD_WEAPON_SEL_MAX) n = SH_HUD_WEAPON_SEL_MAX;
    /* Skip any weapon decl already represented on the wheel. */
    for (i = 0; i < n; i++) {
        if (slots[i].weapon_decl == weapon_decl) return -1;
    }
    /* Prefer the first unowned Page 0 slot (0..7) so custom weapons surface immediately. */
    page0_end = n < 8 ? n : 8;
    for (i = 0; i < page0_end; i++) {
        if (!slots[i].weapon_decl) return i;
    }
    /* Next prefer the first unowned Page 1 slot (8..n-1). */
    for (i = 8; i < n; i++) {
        if (!slots[i].weapon_decl) return i;
    }
    /* Finally append up to the fixed 16-entry idArray<weaponData_t, 16> bound. */
    if (n < SH_HUD_WEAPON_SEL_MAX) {
        *num_weapons = n + 1;
        return n;
    }
    return -1;
}

int sh_weapon_wheel_compute_ammo(int uses_ammo, int has_clip, int no_ammo_cache,
                                 int clip_count, int reserve_count,
                                 int low_warn_count, int hide_warnings,
                                 uint8_t *out_low, uint8_t *out_empty)
{
    int total, show_warn;
    if (out_low) *out_low = 0;
    if (out_empty) *out_empty = 0;
    if (!uses_ammo || !has_clip) return -1;
    total = no_ammo_cache ? clip_count : (clip_count + reserve_count);
    show_warn = (!hide_warnings && low_warn_count > 0) ? 1 : 0;
    if (out_low) *out_low = (uint8_t)((show_warn && total <= low_warn_count) ? 1 : 0);
    if (out_empty) *out_empty = (uint8_t)((show_warn && total == 0) ? 1 : 0);
    return total;
}

const void *sh_weapon_wheel_resolve_wedge(const sh_wheel_slot *slots, int num_weapons, int page, int wedge)
{
    int idx;
    if (!slots || num_weapons <= 0 || wedge < 0 || wedge >= 8) return NULL;
    if (num_weapons > SH_HUD_WEAPON_SEL_MAX) num_weapons = SH_HUD_WEAPON_SEL_MAX;
    if (page < 0) page = 0;
    idx = wedge + page * 8;
    if (idx < num_weapons) {
        if (slots[idx].weapon_decl) return slots[idx].weapon_decl;
        /* Match idMenuScreen_WeaponSelect::GetWeaponForWedge cross-page fallback. */
        {
            int k;
            for (k = wedge; k < num_weapons; k += 8) {
                if (k != idx && slots[k].weapon_decl) return slots[k].weapon_decl;
            }
        }
        return NULL;
    }
    return (wedge < num_weapons) ? slots[wedge].weapon_decl : NULL;
}

int sh_weapon_ammo_clip_max_count(void *item, int native_max, void *inventory, int inv_count,
                                  sh_weapon_inv_get_item_fn get_item, sh_weapon_is_weapon_fn is_weapon,
                                  sh_weapon_clip_size_fn clip_size, sh_weapon_authored_pair_fn authored_pair)
{
    int i;
    if (!item || native_max <= 0 || !inventory || inv_count <= 0 || !get_item || !is_weapon || !clip_size)
        return native_max;
    if (ammo_item_shared_pool(item)) return native_max;
    if (inv_count > 256) inv_count = 256;
    for (i = 0; i < inv_count; i++) {
        void *wep = get_item(inventory, i);
        const uint8_t *base;
        int mode;
        if (!wep || wep == item || !is_weapon(wep)) continue;
        base = *(const uint8_t *const *)((const uint8_t *)wep + 0x30u);
        if (!base) continue;
        for (mode = 0; mode < 2; mode++) {
            const uint8_t *decl;
            const void *ammo_decl;
            int cap;
            if (weapon_ammo_item(wep, mode) != item) continue;
            decl = *(const uint8_t *const *)((const uint8_t *)wep + 0x1898u + (size_t)mode * 400u);
            if (!decl) decl = (mode == 1) ? *(const uint8_t *const *)(base + 0x480u) : base;
            if (!decl || decl[SH_DECL_WEAPON_NO_CACHE_OFF]) return native_max;
            ammo_decl = *(const void *const *)((const uint8_t *)item + 0x30u);
            if (!ammo_decl || (authored_pair && !authored_pair(base, ammo_decl))) return native_max;
            cap = clip_size(wep, mode);
            return (cap > 0 && cap < native_max) ? cap : native_max;
        }
    }
    return native_max;
}

int sh_weapon_decode_level_stats_resize(const uint8_t *fn, const uint8_t **out_resize)
{
    int32_t rel;
    if (!fn || !out_resize) return 0;
    if (fn[SH_WEAP_LEVEL_STATS_RESIZE_OFF] != 0xE8u) return 0;
    memcpy(&rel, fn + SH_WEAP_LEVEL_STATS_RESIZE_OFF + 1, sizeof rel);
    *out_resize = fn + SH_WEAP_LEVEL_STATS_RESIZE_OFF + 5 + rel;
    return 1;
}

int sh_weapon_level_stats_prepare_grow(void *level_stats, const void *weapon_decl,
                                       sh_weapon_stats_resize_fn resize_fn)
{
    uint8_t *ls = (uint8_t *)level_stats;
    uint8_t *list;
    int32_t num, size, i;
    int16_t gran;
    if (!ls || !weapon_decl || !resize_fn) return 0;
    list = *(uint8_t **)(ls + 0x10u);
    num  = *(int32_t *)(ls + 0x18u);
    size = *(int32_t *)(ls + 0x1Cu);
    if (num < 0 || size < 0 || num > SH_WEAP_LEVEL_STATS_MAX_CAP || size >= SH_WEAP_LEVEL_STATS_MAX_CAP)
        return 0;
    if (num > 0) {
        if (!list) return 0;
        for (i = 0; i < num; ++i) {
            if (*(const void *const *)(list + (size_t)i * SH_WEAP_LEVEL_STATS_ENTRY_STRIDE) == weapon_decl)
                return 0;
        }
    }
    if (num < size) return 0;
    if (ls[0x23u] == 1u) ls[0x23u] = 2u;
    gran = *(int16_t *)(ls + 0x20u);
    if (gran <= 1) *(int16_t *)(ls + 0x20u) = 16;
    resize_fn(ls + 0x10u);
    return (*(int32_t *)(ls + 0x1Cu) > num) ? 1 : 0;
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
typedef void         *(*inv_get_item_fn)(void *inv, int index);
typedef void         *(*wep_get_ammo_item_fn)(void *inv, const void *weapon_decl);
typedef float         (*player_get_zoom_frac_fn)(void *player);
typedef void          (*player_clear_zoom_fn)(void *player);
typedef unsigned char (*hands_should_intro_fn)(void *hands, void *weapon);
typedef void          (*give_item_do_action_fn)(void *action, void *activator);
typedef unsigned char (*useable_item_give_fn)(void *comp, void *user, const void *item_entry);
typedef unsigned char (*hands_select_instantly_fn)(void *hands, int slot, void *weapon);
typedef void          (*player_on_weapon_selected_fn)(void *player, void *weapon);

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
static sh_weapon_find_item_fn     g_fn_inv_find_by_decl;
static inv_get_item_fn         g_fn_inv_get_item;
static wep_get_ammo_item_fn    g_fn_wep_get_ammo_item;
static sh_weapon_clip_size_fn  g_fn_clip_size;
static sh_weapon_reload_fn     g_fn_reload_for_mode;
static sh_weapon_reload_amount_fn g_fn_reload_amount;
static player_get_zoom_frac_fn g_fn_player_get_zoom_frac;
static player_clear_zoom_fn    g_fn_player_clear_zoom;
static hands_should_intro_fn   g_fn_should_intro;
static give_item_do_action_fn  g_fn_give_item_do_action;
static useable_item_give_fn    g_fn_useable_item_give;
static hands_select_instantly_fn    g_fn_hands_select_instantly;
static player_on_weapon_selected_fn g_fn_player_on_weapon_selected;

static sh_script_handle handle_for_weap_ply(void *player);
static int push_holster(lua_State *L, void *raw);
static int consume_holster(lua_State *L, int base, int nret, void *raw);
static int push_deploy(lua_State *L, void *raw);

typedef unsigned char (*hands_can_zoom_fn)(void *hands);
typedef void (*apply_weapon_custom_fn)(void *player, void *model, const void *decl_ptr, uint8_t mark_dirty);
static hands_can_zoom_fn g_fn_hands_can_zoom;
static apply_weapon_custom_fn g_fn_apply_weapon_custom;
static void *g_tramp_hands_can_zoom;
static void *g_tramp_apply_weapon_custom;
typedef void (*hands_switch_on_empty_fn)(void *hands);
typedef void (*hands_queue_reload_fn)(void *hands, int slot);
typedef void (*hud_update_info_fn)(void *hud, uint8_t *hud_info);
typedef uint8_t (*quick_flip_fn)(void *menu, const float *stick);
typedef void *(*qf_get_handler_fn)(void *menu_root);
typedef void *(*qf_get_player_fn)(void *handler);
typedef int (*qf_get_wedge_fn)(void *menu, float x, float y, float deadzone);
typedef void (*qf_select_decl_fn)(void *player, const void *decl, uint8_t flag, int extra);
typedef int (*ammo_get_max_fn)(void *ammo_item);
static hands_switch_on_empty_fn g_fn_switch_on_empty;
static hands_queue_reload_fn g_fn_queue_reload;
static hud_update_info_fn g_fn_hud_update_info;
static quick_flip_fn g_fn_quick_flip;
static qf_get_handler_fn g_qf_get_handler;
static qf_get_player_fn g_qf_get_player;
static qf_get_wedge_fn g_qf_get_wedge;
static qf_select_decl_fn g_qf_select_decl;
static const float *g_qf_deadzone;
static ammo_get_max_fn g_fn_ammo_get_max_count;
static void *g_tramp_hud_update_info;
static void *g_tramp_quick_flip;
static void *g_tramp_ammo_get_max_count;
static void *g_tramp_switch_on_empty;
static void *g_tramp_update_reserve;
static const uint8_t *g_update_reserve_return;
static void *g_tramp_reload;
static void *g_tramp_select;
static void *g_tramp_init_for_fire;
static void *g_tramp_should_intro;
static void *g_tramp_give_item_do_action;
static void *g_tramp_useable_wep_give;
static int   g_select_hooked;
static int   g_fire_hooked;
static int   g_apply_custom_hooked;
static int   g_intro_hooks_attempted;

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

/* AddTracer renders immediately, then records the same parameters for remote
 * peers. The visual call is synchronous. Its native 128-slot render model is
 * shared with world hitscans. Scope by manager, model and the current thread. */
typedef void (*tracer_render_fn)(void *, const void *, const float *, const float *, const float *,
                                 float, float, float, unsigned char, float, int, int);
typedef void (*tracer_manager_fn)(void *, const void *, const float *, const float *, const float *,
                                  float, float, float, unsigned char, float, int, int, int);
static void *g_tracer_manager_target, *g_render_tracer_target;
static tracer_manager_fn g_orig_tracer_manager;
static tracer_render_fn g_orig_render_tracer;
static int g_tracer_hooks_ready;

static int hide_tracer_manager(const void *manager)
{
    void *player, *weapon;
    char name[512];
    if (!g_hidden_tracer_count || *((const uint8_t *)manager + SH_WEAP_TRACER_CATCHUP_OFF)) return 0;
    player = sh_entity_local_player();
    weapon = player_equipped_weapon(player);
    return sh_weapon_first_person_tracer_owner(manager, weapon, player, sh_script_camera_first_person_player()) &&
           weapon_decl_name(weapon, name, sizeof name) && sh_weapon_hides_tracers(name);
}

static void detour_tracer_manager(void *manager, const void *mat, const float *start, const float *dir,
                                  const float *end, float speed, float length, float height,
                                  unsigned char ensure, float fraction, int life, int fade, int index)
{
    const void *previous = sh_weapon_tracer_scope(hide_tracer_manager(manager) ? *(const void *const *)manager : NULL);
    __try {
        g_orig_tracer_manager(manager, mat, start, dir, end, speed, length, height, ensure, fraction, life, fade, index);
    } __finally {
        sh_weapon_tracer_scope(previous);
    }
}

static void detour_render_tracer(void *model, const void *mat, const float *start, const float *dir,
                                 const float *end, float speed, float length, float height,
                                 unsigned char ensure, float fraction, int life, int fade)
{
    if (sh_weapon_submit_tracer_model(model)) {
        g_orig_render_tracer(model, mat, start, dir, end, speed, length, height, ensure, fraction, life, fade);
    }
#ifdef SH_DIAG
    else if (!InterlockedExchange(&g_logged_tracer_hide, 1)) {
        backend_log("SCRIPTS: suppressed local first-person weapon tracer");
    }
#endif
}

typedef float (*player_spread_fn)(void *player, int mode);
static player_spread_fn g_orig_spread;
static void *g_spread_target;
static uint32_t g_player_spread_off, g_decl_spread_off;

typedef void (*update_spread_fn)(void *);
static update_spread_fn g_update_spread;
static void *g_update_spread_target;
static uint32_t g_motion_run_off, g_motion_fire_count_off;

static const uint8_t *spread_mode_decl(const uint8_t *weapon, const uint8_t *decl, int mode)
{
    const uint8_t *override = *(const uint8_t *const *)(weapon + 0x1898u + 400u * (size_t)mode);
    if (override) return override;
    return decl && mode == 1 ? *(const uint8_t *const *)(decl + 0x480) : decl;
}

static void motion_command(void *player, int moving)
{
    motion_spread_player *record;
    if (!g_motion_profile_count) return;
    AcquireSRWLockExclusive(&g_spread_lock);
    for (record = g_motion_spread_players; record; record = record->next) {
        if (record->player == player) { record->moving = moving; break; }
    }
    ReleaseSRWLockExclusive(&g_spread_lock);
}

static void detour_update_spread(void *player)
{
    const sh_script_engine *engine;
    const uint8_t *weapon, *decl, *effective;
    const char *name;
    const float *params;
    int mode, now, count, crouched = 0, ground = 0, zoom, full_zoom, elapsed = 0, added = 0;
    uint32_t sid;
    float run, speed = 0, cap;
    sh_weapon_spread_curve *curves, *kick;
    motion_spread_player **link, *record;
    spread_response *profile;
    g_update_spread(player);
    if (!g_motion_profile_count || !player) return;
    weapon = player_equipped_weapon(player);
    decl = weapon ? *(const uint8_t *const *)(weapon + 0x30) : NULL;
    name = decl ? sh_script_reflect_name_of(decl) : NULL;
    mode = weapon ? *(const int *)(weapon + SH_WEAPON_FIRE_MODE_OFF) : -1;
    engine = sh_script_api_engine();
    if (!engine || !engine->spawn_id || !engine->resolve) return;
    sid = engine->spawn_id(player);
    AcquireSRWLockExclusive(&g_spread_lock);
    profile = name ? find_spread_response(name) : NULL;
    link = &g_motion_spread_players;
    while ((record = *link) != NULL) {
        if (record->player == player) break;
        if (engine->resolve(record->spawn_id) != record->player) { *link = record->next; free(record); }
        else link = &record->next;
    }
    if (!profile || profile->movement_rate <= 0 || mode < 0 || mode > 1 || sid == SH_SCRIPT_SPAWN_ID_NONE) {
        if (record) { *link = record->next; free(record); }
        goto done;
    }
    effective = spread_mode_decl(weapon, decl, mode);
    if (!effective) goto done;
    params = (const float *)(effective + g_decl_spread_off);
    cap = params[9];
    run = *(const float *)((const uint8_t *)player + g_motion_run_off);
    if (cap <= 0 || !isfinite(run) || run <= 0 || !sh_script_player_crouch_state(player, &crouched) ||
        !sh_script_player_ground_speed(player, &ground, &speed)) goto done;
    curves = (sh_weapon_spread_curve *)((uint8_t *)player + g_player_spread_off) + mode * 2;
    kick = curves + 1;
    now = curves->start; /* Original simulation update's game tick, unaffected by render sampling. */
    count = ((const int *)(weapon + g_motion_fire_count_off))[mode];
    zoom = (weapon[SH_WEAPON_ZOOMED_OFF] & 1) != 0;
    full_zoom = zoom && g_fn_player_get_zoom_frac(player) >= 1.0f;
    if (!record) {
        record = calloc(1, sizeof *record);
        if (!record) goto done;
        *link = record;
    }
    if (record->profile != profile || record->weapon != weapon || record->mode != mode ||
        record->spawn_id != sid || now < record->tick || count < record->shots) {
        record->fraction = 0;
        record->profile = profile;
        record->weapon = weapon;
        record->player = player;
        record->spawn_id = sid;
        record->mode = mode;
    } else {
        elapsed = (int)fmin((double)now - record->tick, INT_MAX);
        added = count - record->shots;
    }
    record->fraction = sh_weapon_motion_step(record->fraction, elapsed, crouched ? profile->crouch_ticks : (int)params[15],
                    profile->movement_rate, profile->movement_threshold, speed / run,
                    record->moving, ground, full_zoom, added, params[8] / cap);
    record->tick = now;
    record->shots = count;
    /* Remove the inherited hip component on entry only; subsequent ADS updates
     * and authored zoom-specific shot additions use the native interpolation. */
    if (!zoom || !record->zoomed) {
        float value = zoom ? 0 : record->fraction * cap;
        kick->start = now;
        kick->duration = 0;
        kick->inverse = 0;
        kick->from = kick->to = kick->value = value;
        kick->sample = now;
    }
    record->zoomed = zoom;
done:
    ReleaseSRWLockExclusive(&g_spread_lock);
}

static int want_motion_spread_hook(void)
{
    const sh_rf_host *host = sh_script_reflect_host();
    sh_rf_field speed, count;
    if (g_update_spread) return 1;
    if (!host || !g_update_spread_target || !g_fn_player_get_zoom_frac ||
        !sh_rf_find_field(host, "idPlayer", "runSpeed", &speed) || speed.size != sizeof(float) ||
        !sh_rf_find_field(host, "idWeapon", "fireModeFireCount", &count) || count.size != 2 * sizeof(int) ||
        !sh_script_player_observe_move_command(motion_command)) return 0;
    g_motion_run_off = speed.offset;
    g_motion_fire_count_off = count.offset;
    g_update_spread = (update_spread_fn)hook_prepare(g_update_spread_target, detour_update_spread, SH_WEAP_UPDATE_SPREAD_STOLEN);
    if (!g_update_spread || hook_commit(g_update_spread) != B2_PATCH_OK) {
        if (g_update_spread) hook_unpatch(g_update_spread);
        g_update_spread = NULL;
        return 0;
    }
    return 1;
}

static float detour_player_spread(void *player, int mode)
{
    uint8_t *weapon;
    const uint8_t *decl;
    const char *name;
    const float *params;
    spread_response *row;
    sh_weapon_spread_curve *curves;
    float native, standing, pose_range, pose_min, crouch_range = 0;
    int crouched = 0, crouch_ticks = 0, found;
    if (!g_spread_count || !player || mode < 0 || mode > 1) return g_orig_spread(player, mode);
    weapon = (uint8_t *)player_equipped_weapon(player);
    if (!weapon || (weapon[SH_WEAPON_ZOOMED_OFF] & 1)) return g_orig_spread(player, mode);
    decl = *(const uint8_t *const *)(weapon + 0x30);
    name = decl ? sh_script_reflect_name_of(decl) : NULL;
    AcquireSRWLockShared(&g_spread_lock);
    row = name ? find_spread_response(name) : NULL;
    found = row != NULL;
    if (row) {
        crouch_range = row->crouch_range;
        crouch_ticks = row->crouch_ticks;
    }
    ReleaseSRWLockShared(&g_spread_lock);
    if (!found || !sh_script_player_crouch_state(player, &crouched)) return g_orig_spread(player, mode);
    /* Use the selected mode's own declaration. Mode overrides use the same
     * cached effective decls as the native ammo path. */
    decl = spread_mode_decl(weapon, decl, mode);
    if (!decl) return g_orig_spread(player, mode);
    params = (const float *)(decl + g_decl_spread_off);
    standing = params[9]; /* spreadAdditionMax */
    if (standing <= 0) return g_orig_spread(player, mode);
    pose_min = crouched ? params[3] : params[1];
    pose_range = crouched ? crouch_range : standing;
    curves = (sh_weapon_spread_curve *)((uint8_t *)player + g_player_spread_off) + mode * 2;
    sh_weapon_spread_return(curves + 1, standing, crouched ? crouch_ticks : (int)params[15]);
    native = g_orig_spread(player, mode);
    return sh_weapon_spread_value(native, curves[0].value, curves[1].value, pose_min, standing, pose_range);
}

static int want_spread_hook(void)
{
    const sh_rf_host *host = sh_script_reflect_host();
    sh_rf_field player, decl;
    if (g_orig_spread) return 1;
    if (!g_spread_target || !host ||
        !sh_rf_find_field(host, "idPlayer", "weaponSpread", &player) || player.size != 4 * sizeof(sh_weapon_spread_curve) ||
        !sh_rf_find_field(host, "idDeclWeapon", "spreadParams", &decl) || decl.size != 84) return 0;
    g_player_spread_off = player.offset;
    g_decl_spread_off = decl.offset;
    g_orig_spread = (player_spread_fn)hook_prepare_rip_cmp32(g_spread_target, detour_player_spread,
                                             SH_WEAP_SPREAD_STOLEN, SH_WEAP_SPREAD_CMP_OFF);
    if (!g_orig_spread || hook_commit(g_orig_spread) != B2_PATCH_OK) {
        if (g_orig_spread) hook_unpatch(g_orig_spread);
        g_orig_spread = NULL;
        return 0;
    }
    return 1;
}

static int want_tracer_hooks(void)
{
    if (g_tracer_hooks_ready) return 1;
    if (!g_tracer_manager_target || !g_render_tracer_target) return 0;
    if (!sh_script_camera_want_view()) return 0;
    if (!g_orig_render_tracer) {
        g_orig_render_tracer = (tracer_render_fn)hook_prepare_rip_cmp32(g_render_tracer_target, detour_render_tracer,
                SH_WEAP_RENDER_TRACER_STOLEN, SH_WEAP_RENDER_TRACER_CMP_OFF);
        if (!g_orig_render_tracer || hook_commit(g_orig_render_tracer) != B2_PATCH_OK) {
            if (g_orig_render_tracer) hook_unpatch(g_orig_render_tracer);
            g_orig_render_tracer = NULL;
            return 0;
        }
    }
    g_orig_tracer_manager = (tracer_manager_fn)hook_prepare(g_tracer_manager_target, detour_tracer_manager,
                                                           SH_WEAP_TRACER_MANAGER_STOLEN);
    if (!g_orig_tracer_manager || hook_commit(g_orig_tracer_manager) != B2_PATCH_OK) {
        if (g_orig_tracer_manager) hook_unpatch(g_orig_tracer_manager);
        g_orig_tracer_manager = NULL;
        return 0;
    }
    g_tracer_hooks_ready = 1;
    backend_log("SCRIPTS: first-person weapon tracer presentation installed");
    return 1;
}

static int we_active_weapon(void *player, char *out, size_t cap)
{
    void *wep = player_equipped_weapon(player);
    return wep ? weapon_decl_name(wep, out, cap) : 0;
}

/* GiveItem can receive any inventory decl. Only pass a confirmed weapon
 * instance to the weapon vtable, including when a pickup grants extra ammo. */
static void *inventory_weapon_for_grant(void *player, const void *decl, const char *name)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *inv;
    if (!player || !decl || !name || !*name || !e || !e->decl || !g_fn_inv_find_by_decl ||
        e->decl("weapon", name) != decl) return NULL;
    inv = player_inventory(player);
    if (!inv) return NULL;
    __try {
        return g_fn_inv_find_by_decl(inv, decl);
    } __except (av_only(GetExceptionCode())) {
        return NULL;
    }
}

static void finish_weapon_grant(void *player, const void *decl, const char *name, void *before)
{
    void *weapon;
    if (before) return;
    weapon = inventory_weapon_for_grant(player, decl, name);
    if (weapon) sh_weapon_finish_acquisition(before, weapon, player_inventory(player),
                                            g_fn_inv_find_by_decl, g_fn_clip_size);
}

static int we_give_weapon(void *player, const char *decl_name)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *decl, *before;
    int ok = 0;
    sh_script_earg a[2] = {0};
    sh_script_earg s[2] = {0};
    if (!player || !decl_name || !decl_name[0] || !e || !e->decl) return 0;
    decl = e->decl("weapon", decl_name);
    if (!decl) decl = e->decl("entityDef", decl_name);
    before = inventory_weapon_for_grant(player, decl, decl_name);
    if (decl) {
        a[0].type = 'd'; a[0].p = decl;
        a[1] = sh_script_earg_int(1);
        ok = sh_script_api_event(player, "giveItem", a, 2, NULL);
    }
    /* Fallback: giveInventoryItem(string declName, int count) per engine event signature. */
    if (!ok) {
        s[0] = sh_script_earg_text('s', decl_name);
        s[1] = sh_script_earg_int(1);
        ok = sh_script_api_event(player, "giveInventoryItem", s, 2, NULL);
    }
    if (ok) finish_weapon_grant(player, decl, decl_name, before);
    return ok;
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
 * ammo_name == NULL or "active": the item the weapon holds for its fire mode, else the reserve
 * ammo_name == "clip":           the item the weapon holds for its fire mode
 * ammo_name == "reserve":        inventory reserve pool via WeaponGetAmmoItem, else the item the weapon holds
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

        if (weapon) {
            fire_mode = *(const int *)((const uint8_t *)weapon + SH_WEAPON_FIRE_MODE_OFF);
            if (fire_mode < 0 || fire_mode > 1) fire_mode = 0;
            wep_decl = *(const void *const *)((const uint8_t *)weapon + 0x30u);
            if (inv && wep_decl && g_fn_wep_get_ammo_item) {
                reserve = g_fn_wep_get_ammo_item(inv, wep_decl);
            }
        }

        if (!ammo_name || !ammo_name[0] || !_stricmp(ammo_name, "active")) {
            item = weapon_ammo_item(weapon, fire_mode);
            if (!item) item = reserve;
        } else if (!_stricmp(ammo_name, "clip")) {
            item = weapon_ammo_item(weapon, fire_mode);
        } else if (!_stricmp(ammo_name, "reserve")) {
            item = reserve ? reserve : weapon_ammo_item(weapon, fire_mode);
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

static int clip_pool_name(const char *name)
{
    return !name || !*name || !_stricmp(name, "active") || !_stricmp(name, "clip");
}

static int we_weapon_ammo(void *player, const char *ammo_name, sh_weapon_ammo_info *out)
{
    void *wep, *reserve = NULL, *item;
    int rcnt = 0, rmax = 0;
    if (!player || !out) return 0;
    memset(out, 0, sizeof *out);
    wep = player_equipped_weapon(player);
    if (clip_pool_name(ammo_name) || !_stricmp(ammo_name, "reserve")) {
        weapon_magazine_items mag;
        if (magazine_items(wep, player_inventory(player), -1, g_fn_inv_find_by_decl, g_fn_clip_size, &mag)) {
            if (mag.reserve && !ammo_item_read(mag.reserve, &out->reserve, &rmax)) return 0;
            if (clip_pool_name(ammo_name)) {
                out->max_count = mag.capacity;
                out->separate_reserve = 1;
                return ammo_item_read(mag.clip, &out->count, NULL);
            }
            out->count = out->reserve;
            out->max_count = rmax;
            return 1;
        }
    }
    item = resolve_ammo_item(player, wep, ammo_name, &reserve);
    if (!item || !ammo_item_read(item, &out->count, &out->max_count)) return 0;
    if (reserve && reserve != item && ammo_item_read(reserve, &rcnt, &rmax)) {
        out->reserve = rcnt;
        out->separate_reserve = 1;
    } else {
        out->reserve = out->count;
    }
    return 1;
}

/* A reloadable magazine and its reserve are separate items of the same ammo
 * decl. GetClipSize applies the selected clip recipe and capacity upgrades.
 * The reserve item disappears from inventory when its last round is loaded. */
static int we_weapon_magazine(void *player, int *loaded, int *capacity, int *reserve)
{
    weapon_magazine_items mag;
    if (!magazine_items(player_equipped_weapon(player), player_inventory(player), -1,
                        g_fn_inv_find_by_decl, g_fn_clip_size, &mag) ||
        !ammo_item_read(mag.clip, loaded, NULL)) return 0;
    *capacity = mag.capacity;
    *reserve = 0;
    return !mag.reserve || ammo_item_read(mag.reserve, reserve, NULL);
}

static int we_set_ammo_on_weapon(void *player, void *wep, const char *ammo_name, int amount)
{
    void *reserve = NULL, *item;
    int is_clip_query;
    int ok = 0;
    if (!player || amount < 0) return 0;
    is_clip_query = clip_pool_name(ammo_name);
    if (wep && (is_clip_query || !_stricmp(ammo_name, "reserve"))) {
        weapon_magazine_items mag;
        void *inv = player_inventory(player);
        if (magazine_items(wep, inv, -1, g_fn_inv_find_by_decl, g_fn_clip_size, &mag)) {
            __try {
                if (is_clip_query)
                    return ammo_item_set_count(mag.clip, amount > mag.capacity ? mag.capacity : amount);
                if (!mag.reserve) {
                    sh_script_earg args[2] = {0};
                    if (amount == 0) return 1;
                    /* The last reload can remove an empty reserve from inventory.
                     * Give the matching decl once, then set its exact count. */
                    args[0].type = 'd'; args[0].p = (void *)mag.ammo;
                    args[1] = sh_script_earg_int(1);
                    if (!sh_script_api_event(player, "giveItem", args, 2, NULL)) return 0;
                    mag.reserve = g_fn_inv_find_by_decl(inv, mag.ammo);
                }
                return mag.reserve && mag.reserve != mag.clip && ammo_item_set_count(mag.reserve, amount);
            } __except (av_only(GetExceptionCode())) {
                return 0;
            }
        }
    }
    if (is_clip_query && wep) {
        __try {
            void *item0 = weapon_ammo_item(wep, 0);
            void *item1 = weapon_ammo_item(wep, 1);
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
    sh_script_weapon_cancel_take(sid, new_wep, (void *)new_decl, decl_name);
    if (instant && new_wep && g_fn_hands_select_instantly) {
        uint8_t *hands = player_hands_ptr(player);
        void *sel_cur = already_removed_old ? player_equipped_weapon(player) : cur_wep;
        char new_name[256] = "";
        int want_holster = sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_HOLSTER);
        int want_deploy = sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_DEPLOY);
        int blocked = 0;

        (void)weapon_decl_name(new_wep, new_name, sizeof new_name);
        if (want_holster && old_name[0] && cur_wep != new_wep) {
            weap_hook_ctx ctx = { handle_for_weap_ply(player), old_name, new_name[0] ? new_name : decl_name, 0, 0 };
            if (ctx.ply_h &&
                sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_HOLSTER, push_holster, consume_holster, &ctx) &&
                ctx.suppress) {
                blocked = 1;
            }
        }
        if (!blocked && hands) {
            __try {
                uint8_t *p = (uint8_t *)player;
                *(int32_t *)(p + SH_PLAYER_PENDING_QUICK_SLOT_OFF) = -1;
                *(int32_t *)(p + SH_PLAYER_INSTANT_SWITCH_OFF) = 0;
                *(int32_t *)(p + SH_PLAYER_NEXT_WEAP_CHANGE_OFF) = 0;
                *(uint8_t *)(p + SH_PLAYER_FORCE_INTRO_OFF) = 0;
                if (g_fn_hands_select_instantly(hands, SH_HANDS_SLOT_RIGHT, new_wep)) {
                    if (sel_cur && sel_cur != new_wep) {
                        void **vt = *(void ***)sel_cur;
                        typedef void (*wep_set_zoomed_fn)(void *, int);
                        wep_set_zoomed_fn fn = vt ? (wep_set_zoomed_fn)vt[SH_WEAPON_VT_SET_ZOOMED / sizeof(void *)] : NULL;
                        if (fn) fn(sel_cur, 0);
                    }
                    if (g_fn_player_on_weapon_selected) {
                        g_fn_player_on_weapon_selected(player, new_wep);
                    } else {
                        void **vt = *(void ***)new_wep;
                        typedef void (*wep_select_fn)(void *, void *);
                        typedef void (*wep_set_zoomed_fn)(void *, int);
                        if (vt) {
                            wep_select_fn on_sel = (wep_select_fn)vt[SH_WEAPON_VT_ON_SELECT / sizeof(void *)];
                            wep_set_zoomed_fn set_zoomed = (wep_set_zoomed_fn)vt[SH_WEAPON_VT_SET_ZOOMED / sizeof(void *)];
                            if (on_sel) on_sel(new_wep, player);
                            if (set_zoomed) set_zoomed(new_wep, 0);
                        }
                    }
                    *(int32_t *)(p + SH_PLAYER_PENDING_QUICK_SLOT_OFF) = -1;
                    *(int32_t *)(p + SH_PLAYER_INSTANT_SWITCH_OFF) = 0;
                    *(int32_t *)(p + SH_PLAYER_NEXT_WEAP_CHANGE_OFF) = 0;
                    *(uint8_t *)(p + SH_PLAYER_FORCE_INTRO_OFF) = 0;
                    ok = 1;
                }
            } __except (av_only(GetExceptionCode())) {
                ok = 0;
            }
        }
        if (ok && want_deploy && new_name[0]) {
            weap_hook_ctx ctx = { handle_for_weap_ply(player), new_name, NULL, 0, 0 };
            if (ctx.ply_h) sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_DEPLOY, push_deploy, NULL, &ctx);
        }
    } else if (new_wep && g_fn_select) {
        void *sel_cur = already_removed_old ? player_equipped_weapon(player) : cur_wep;
        __try {
            /* 4th arg (idHands+0x10308) is forceIntroBringup, NOT instant: passing 1
             * unconditionally plays bringup_intro (ignoring hasIntroBringup/playedIntroBringUp). */
            g_fn_select(player, sel_cur, new_wep, 0);
            if (already_removed_old) {
                uint8_t *p = (uint8_t *)player;
                *(int32_t *)(p + SH_PLAYER_PENDING_QUICK_SLOT_OFF) = -1;
                *(int32_t *)(p + SH_PLAYER_INSTANT_SWITCH_OFF) = 0;
                *(int32_t *)(p + SH_PLAYER_NEXT_WEAP_CHANGE_OFF) = 0;
                *(uint8_t *)(p + SH_PLAYER_FORCE_INTRO_OFF) = 0;
            }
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

/* SetZoom reads the per-player game-time group to sample these tracks. */
static int we_retime_weapon_zoom(void *player, int enter_ms, int exit_ms)
{
    uint8_t *p = (uint8_t *)player;
    void *gm = sh_entity_gamemgr();
    int ok = 0;
    if (!p || !gm || !player_equipped_weapon(player)) return 0;
    __try {
        sh_zoom_track *fov = (sh_zoom_track *)(p + 0xce74);
        sh_zoom_track *blend = (sh_zoom_track *)(p + 0xce90);
        void **vt = *(void ***)gm;
        typedef const int *(*time_fn)(void *, int *, int);
        int time_buf[4];
        const int *now = ((time_fn)vt[0x810 / sizeof(void *)])(gm, time_buf, 1);
        if (now) ok = sh_weapon_retime_zoom(fov, blend, *now, enter_ms, exit_ms);
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int we_weapon_state(void *player, sh_weapon_state_info *out)
{
    void *wep;
    int ok = 0;
    if (!player || !out) return 0;
    memset(out, 0, sizeof *out);
    out->spread = -1.0f;
    wep = player_equipped_weapon(player);
    if (!wep) return 0;
    (void)weapon_decl_name(wep, out->weapon, sizeof out->weapon);
    __try {
        const uint8_t *w = (const uint8_t *)wep;
        const uint8_t *p = (const uint8_t *)player;
        int fm = *(const int *)(w + SH_WEAPON_FIRE_MODE_OFF);
        float hands_zoom = *(const float *)(p + SH_PLAYER_ZOOM_FRAC_OFF);
        float zf = (isfinite(hands_zoom) && hands_zoom > 0.0f) ? (hands_zoom > 1.0f ? 1.0f : hands_zoom) : 0.0f;
        static uint32_t fire_count_offset;
        if (!fire_count_offset) {
            sh_rf_field field;
            const sh_rf_host *host = sh_script_reflect_host();
            if (host && sh_rf_find_field(host, "idWeapon", "fireModeFireCount", &field) && field.size == 8)
                fire_count_offset = field.offset;
        }
        out->fire_mode        = (fm == 1) ? 1 : 0;
        out->shot_count = fire_count_offset ? ((const int *)(w + fire_count_offset))[out->fire_mode] : -1;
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
        {
            static uint32_t player_spread_offset;
            if (!player_spread_offset) {
                sh_rf_field field;
                const sh_rf_host *host = sh_script_reflect_host();
                if (host && sh_rf_find_field(host, "idPlayer", "weaponSpread", &field) &&
                    field.size == 4 * sizeof(sh_weapon_spread_curve))
                    player_spread_offset = field.offset;
            }
            if (player_spread_offset) {
                const sh_weapon_spread_curve *curves =
                    (const sh_weapon_spread_curve *)(p + player_spread_offset) + out->fire_mode * 2;
                float base = curves[0].value;
                float kick = curves[1].value;
                if (isfinite(base) && isfinite(kick)) {
                    float raw = base + kick;
                    if (raw < 0.0f) raw = 0.0f;
                    if (g_spread_count && !out->zoomed && g_decl_spread_off) {
                        const uint8_t *base_decl = *(const uint8_t *const *)(w + 0x30u);
                        const char *dname = base_decl ? sh_script_reflect_name_of(base_decl) : NULL;
                        float crouch_range = 0.0f;
                        int found = 0, crouched = 0;
                        if (dname) {
                            spread_response *row;
                            AcquireSRWLockShared(&g_spread_lock);
                            row = find_spread_response(dname);
                            if (row) { found = 1; crouch_range = row->crouch_range; }
                            ReleaseSRWLockShared(&g_spread_lock);
                        }
                        if (found && sh_script_player_crouch_state(player, &crouched)) {
                            const uint8_t *eff = spread_mode_decl(w, base_decl, out->fire_mode);
                            if (eff) {
                                const float *sp = (const float *)(eff + g_decl_spread_off);
                                float standing = sp[9];
                                if (standing > 0.0f) {
                                    float pose_min = crouched ? sp[3] : sp[1];
                                    float pose_range = crouched ? crouch_range : standing;
                                    raw = sh_weapon_spread_value(raw, base, kick, pose_min, standing, pose_range);
                                }
                            }
                        }
                    }
                    out->spread = raw;
                }
            }
        }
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
    void *ply = NULL, *before = NULL;

    memset(&bag, 0, sizeof bag);
    if (action && sh_script_node_entity_props(action, &bag)) {
        has_props = bag.count > 0 ? 1 : 0;
        has_intro = sh_node_prop_get_bool(&bag, "play_pickup_animation", &play_intro);
        if (!has_intro) has_intro = sh_node_prop_get_bool(&bag, "play_intro", &play_intro);
        has_ammo = sh_node_prop_get_int(&bag, "starting_ammo", &starting_ammo);
    }

    if (action && activator && sh_script_api_kind(activator) == SH_SCRIPT_KIND_PLAYER) {
        __try {
            wdecl = *(const void *const *)((const uint8_t *)action + SH_GIVE_ITEM_DECL_OFF);
        } __except (av_only(GetExceptionCode())) {
            wdecl = NULL;
        }
        read_decl_name_ptr(wdecl, wname, sizeof wname);
        ply = activator;
        before = inventory_weapon_for_grant(ply, wdecl, wname);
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
        finish_weapon_grant(ply, wdecl, wname, before);
        if (has_props) sh_script_weapon_set_props(psid, wname, &bag);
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
    void *prop2 = NULL, *before = NULL;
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
        if (sh_script_api_kind(user) == SH_SCRIPT_KIND_PLAYER)
            before = inventory_weapon_for_grant(user, wdecl, wname);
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
        if (sh_script_api_kind(user) == SH_SCRIPT_KIND_PLAYER)
            finish_weapon_grant(user, wdecl, wname, before);
        sh_script_weapon_set_props(usid, wname, has_props ? &bag : NULL);
        if (has_ammo && starting_ammo >= 0) {
            (void)we_set_weapon_ammo_for(user, wname, NULL, starting_ammo);
        }
    }
    weap_prop_bag_free_local(&bag);
    return ok;
}

/* A shadow or a reference to a stock asset cannot opt a stock weapon into this
 * behavior. Both independent declarations must be authored by one active bundle. */
static int authored_reload_decl(const char *type, const void *decl, sh_modserve_hit *hit)
{
    const char *name = sh_script_reflect_name_of(decl);
    char request[512];
    int len;
    if (!name || _strnicmp(name, "mods/", 5)) return 0;
    len = snprintf(request, sizeof request, "generated/decls/%s/%s.decl", type, name);
    return len > 0 && (size_t)len < sizeof request && sh_modserve_lookup(request, hit) &&
           hit->is_decl && !hit->is_stock && !hit->is_shadow && hit->bundle_id;
}

static int authored_reload_pair(const void *weapon_decl, const void *ammo_decl)
{
    sh_modserve_hit weapon, ammo;
    return authored_reload_decl("weapon", weapon_decl, &weapon) && authored_reload_decl("ammo", ammo_decl, &ammo) &&
           !strcmp(weapon.bundle_id, ammo.bundle_id);
}

enum { PICKUP_AVAILABLE = 14, PICKUP_PROMPT = 15, PICKUP_USE = 17, PICKUP_ACTIVATE = 19 };
typedef unsigned char (*pickup_use_fn)(void *, void *, int);
static void **g_pickup_vtable;
static sh_weapon_pickup_gate_fn g_pickup_available, g_pickup_prompt, g_pickup_activate;
static pickup_use_fn g_pickup_use;

static int pickup_alternate(void *component, void *actor, sh_weapon_pickup_entry *row)
{
    return actor && sh_script_api_kind(actor) == SH_SCRIPT_KIND_PLAYER &&
           sh_weapon_pickup_alternate(component, player_equipped_weapon(actor), player_inventory(actor),
                                     g_fn_inv_find_by_decl, g_fn_clip_size, authored_reload_pair, row);
}

static unsigned char pickup_available(void *component, void *actor)
{
    sh_weapon_pickup_entry row;
    return sh_weapon_pickup_gate(component, actor, pickup_alternate(component, actor, &row) ? &row : NULL,
                                 g_pickup_available);
}

static unsigned char pickup_prompt(void *component, void *actor)
{
    sh_weapon_pickup_entry row;
    return sh_weapon_pickup_gate(component, actor, pickup_alternate(component, actor, &row) ? &row : NULL,
                                 g_pickup_prompt);
}

static unsigned char give_pickup_alternate(void *component, void *actor, const sh_weapon_pickup_entry *row)
{
    useable_item_give_fn give = (useable_item_give_fn)g_tramp_useable_wep_give;
    if (!give) give = g_fn_useable_item_give;
    if (!sh_weapon_pickup_gate(component, actor, row, g_pickup_prompt) ||
        !sh_weapon_pickup_gate(component, actor, row, g_pickup_available) ||
        !give(component, actor, row)) return 0;
    ((uint8_t *)component)[0x120] = 1; /* alternateGiven, consumed by idProp2 */
    return 1;
}

static unsigned char pickup_use(void *component, void *actor, int mode)
{
    sh_weapon_pickup_entry row;
    if (pickup_alternate(component, actor, &row)) return give_pickup_alternate(component, actor, &row);
    return g_pickup_use(component, actor, mode);
}

static unsigned char pickup_activate(void *component, void *actor)
{
    sh_weapon_pickup_entry row;
    if (pickup_alternate(component, actor, &row)) return give_pickup_alternate(component, actor, &row);
    return g_pickup_activate(component, actor);
}

static void install_pickup_slots(void)
{
    void **vt = g_pickup_vtable;
    const size_t span = (PICKUP_ACTIVATE - PICKUP_AVAILABLE + 1) * sizeof(void *);
    DWORD protect;
    if (!vt || !g_fn_inv_find_by_decl || !g_fn_clip_size || !g_fn_useable_item_give) return;
    if (!VirtualProtect(vt + PICKUP_AVAILABLE, span, PAGE_READWRITE, &protect)) return;
    g_pickup_available = (sh_weapon_pickup_gate_fn)vt[PICKUP_AVAILABLE];
    g_pickup_prompt = (sh_weapon_pickup_gate_fn)vt[PICKUP_PROMPT];
    g_pickup_use = (pickup_use_fn)vt[PICKUP_USE];
    g_pickup_activate = (sh_weapon_pickup_gate_fn)vt[PICKUP_ACTIVATE];
    InterlockedExchangePointer(&vt[PICKUP_AVAILABLE], (void *)pickup_available);
    InterlockedExchangePointer(&vt[PICKUP_PROMPT], (void *)pickup_prompt);
    InterlockedExchangePointer(&vt[PICKUP_USE], (void *)pickup_use);
    InterlockedExchangePointer(&vt[PICKUP_ACTIVATE], (void *)pickup_activate);
    VirtualProtect(vt + PICKUP_AVAILABLE, span, protect, &protect);
    backend_log("SCRIPTS: weapon pickup alternate reserve slots installed");
}

/* Resolve from the running image; declaration offsets from earlier builds differ. */
static struct {
    uint32_t looping, blended, zoom_state, hands_flags;
} g_loop_zoom;

static int resolve_loop_zoom_fields(void)
{
    const sh_rf_host *host = sh_script_reflect_host();
    sh_rf_field loop, zoom, blend, state, flags;
    if (!host || !sh_rf_find_field(host, "idDeclWeapon", "hasLoopingShootState", &loop) || loop.size != 1 ||
        !sh_rf_find_field(host, "idDeclWeapon", "ironSightZoom", &zoom) || !zoom.type ||
        !sh_rf_find_field(host, zoom.type, "hasBlendedZoom", &blend) || blend.size != 1 ||
        !sh_rf_find_field(host, zoom.type, "zoomShootState", &state) || state.size != sizeof(void *) ||
        !sh_rf_find_field(host, "idHands", "handsFlags", &flags) || flags.size < 6)
        return 0;
    g_loop_zoom.looping = loop.offset;
    g_loop_zoom.blended = zoom.offset + blend.offset;
    g_loop_zoom.zoom_state = zoom.offset + state.offset;
    g_loop_zoom.hands_flags = flags.offset;
    return 1;
}

static unsigned char detour_hands_can_zoom(void *hands)
{
    int allow = 0;
    if (((hands_can_zoom_fn)g_tramp_hands_can_zoom)(hands)) return 1;
    __try {
        const uint8_t *h = (const uint8_t *)hands;
        int dest = *(const int *)(h + SH_HANDS_DEST_STATE_OFF);
        /* A hidden, melee, reload or other ordinary state must keep its stock policy. */
        if (dest == 8 || dest == 18 || dest == 0) {
            void *player = *(void *const *)(h + SH_HANDS_OWNER_OFF);
            const uint8_t *weapon = (const uint8_t *)player_equipped_weapon(player);
            const uint8_t *decl = weapon ? *(const uint8_t *const *)(weapon + 0x30) : NULL;
            if (decl && decl[g_loop_zoom.looping] && decl[g_loop_zoom.blended]) {
                const char *zoom_state = *(const char *const *)(decl + g_loop_zoom.zoom_state);
                sh_hands_state_info st;
                if (zoom_state && we_hands_state(player, &st)) {
                    allow = sh_weapon_loop_zoom_allowed(h + g_loop_zoom.hands_flags, dest, st.node, st.weapon,
                                decl[g_loop_zoom.looping], decl[g_loop_zoom.blended], zoom_state);
                }
            }
        }
    } __except (av_only(GetExceptionCode())) { allow = 0; }
    return (unsigned char)allow;
}

/* UpdateWeapon asks inventory for its first compatible ammo item. A weapon with
 * multiple ammo types may own an empty stack before the current clip's reserve. */
static void *detour_get_ammo_item(void *inventory, const void *weapon_decl)
{
    void *first = ((wep_get_ammo_item_fn)g_tramp_update_reserve)(inventory, weapon_decl);
    int count;
    if (_ReturnAddress() == g_update_reserve_return && first && ammo_item_read(first, &count, NULL) && count == 0) {
        /* Both player inventory getters at this call site return this + 0x9900. */
        void *player = (uint8_t *)inventory - SH_PLAYER_INVENTORY_OFF;
        void *reserve = sh_weapon_empty_magazine_reserve(player_equipped_weapon(player), inventory,
                                                         g_fn_inv_find_by_decl, g_fn_clip_size, authored_reload_pair);
        if (reserve) return reserve;
    }
    return first;
}

static void detour_switch_on_empty(void *hands)
{
    void *player = *(void **)((uint8_t *)hands + SH_HANDS_OWNER_OFF);
    if (player && sh_weapon_empty_magazine_reserve(player_equipped_weapon(player), player_inventory(player),
                                                    g_fn_inv_find_by_decl, g_fn_clip_size, authored_reload_pair)) {
        g_fn_queue_reload(hands, SH_HANDS_SLOT_RIGHT);
        return;
    }
    ((hands_switch_on_empty_fn)g_tramp_switch_on_empty)(hands);
}

static void detour_reload_for_mode(void *weapon, int mode, void *inventory)
{
    sh_weapon_reload_for_mode(weapon, mode, inventory, (sh_weapon_reload_fn)g_tramp_reload,
                              g_fn_inv_find_by_decl, g_fn_clip_size, g_fn_reload_amount, authored_reload_pair);
}

static int item_is_weapon(void *item)
{
    const sh_script_engine *e = sh_script_api_engine();
    const void *item_decl;
    const char *s;
    void *wdecl;
    /* idInventoryItem inherits from idManagedClass (not idEntity), so never pass it to
     * e->is_class / e->def_name (which read idEntity offsets). Every idInventoryItem carries
     * its idDeclInventory* at +0x30; matching against e->decl("weapon", name) is exact and safe. */
    if (!item || !e || !e->decl) return 0;
    item_decl = *(const void *const *)((const uint8_t *)item + 0x30u);
    if (!item_decl) return 0;
    s = sh_script_reflect_name_of(item_decl);
    if (!s || !s[0]) return 0;
    wdecl = e->decl("weapon", s);
    return (wdecl && item_decl == wdecl) ? 1 : 0;
}

/* Bug 1: Populate custom owned selectable weapons missing from player->masterWeaponList
 * onto idHudWeaponSelectorInfo (Page 0 unowned slots first, then Page 1, then tail up to 16). */
static void detour_player_hud_update_info(void *hud, uint8_t *hud_info)
{
    ((hud_update_info_fn)g_tramp_hud_update_info)(hud, hud_info);
    if (!hud || !hud_info || !g_fn_inv_get_item) return;
    __try {
        void *player, *inv;
        sh_wheel_slot *slots;
        int *num_weapons_ptr;
        int count, i;
        if ((*(const uint32_t *)((const uint8_t *)hud + SH_PLAYER_HUD_FLAGS_OFF) & 0x8000u) == 0u) return;
        if (hud_info[SH_HUD_WEAPON_SEL_SHOW_OFF] == 0) return;
        player = *(void *const *)((const uint8_t *)hud + SH_PLAYER_HUD_OWNER_OFF);
        if (!player) return;
        inv = player_inventory(player);
        if (!inv) return;
        count = *(const int *)((const uint8_t *)inv + 8u);
        if (count <= 0) return;
        if (count > 256) count = 256;
        slots = (sh_wheel_slot *)(hud_info + SH_HUD_WEAPON_SEL_SLOTS_OFF);
        num_weapons_ptr = (int *)(hud_info + SH_HUD_WEAPON_SEL_NUM_OFF);
        for (i = 0; i < count; i++) {
            void *w = g_fn_inv_get_item(inv, i);
            const uint8_t *base_decl;
            int slot_idx, fire_mode, raw_uses, is_inf, slot_uses;
            void *clip = NULL;
            const uint8_t *ammo_decl = NULL;
            const uint8_t *eff_decl = NULL;
            int clip_count = 0, reserve_count = 0, low_warn = 0, no_cache = 1, hide_warn = 0;
            uint8_t low_flag = 0, empty_flag = 0;
            typedef uint8_t (*uses_ammo_fn)(void *, int);
            typedef uint8_t (*is_inf_fn)(void *);
            void **vt;
            if (!w || !item_is_weapon(w)) continue;
            if (*(const int *)((const uint8_t *)w + SH_INV_ITEM_PENDING_DROP_OFF) != 0) continue;
            base_decl = *(const uint8_t *const *)((const uint8_t *)w + 0x30u);
            if (!base_decl || base_decl[SH_DECL_WEAPON_SELECTABLE_OFF] == 0) continue;
            slot_idx = sh_weapon_wheel_alloc_slot(slots, num_weapons_ptr, base_decl);
            if (slot_idx < 0) continue;
            fire_mode = *(const int *)((const uint8_t *)w + SH_WEAPON_FIRE_MODE_OFF);
            if (fire_mode != 1) fire_mode = 0;
            vt = *(void ***)w;
            raw_uses = (vt && vt[SH_WEAPON_VT_USES_AMMO / sizeof(void *)])
                           ? (((uses_ammo_fn)vt[SH_WEAPON_VT_USES_AMMO / sizeof(void *)])(w, fire_mode) != 0) : 0;
            is_inf = (vt && vt[SH_WEAPON_VT_IS_INFINITE_AMMO / sizeof(void *)])
                         ? (((is_inf_fn)vt[SH_WEAPON_VT_IS_INFINITE_AMMO / sizeof(void *)])(w) != 0) : 0;
            slot_uses = (raw_uses && !is_inf) ? 1 : 0;
            clip = weapon_ammo_item(w, fire_mode);
            if (clip) ammo_decl = *(const uint8_t *const *)((const uint8_t *)clip + 0x30u);
            if (raw_uses && clip && ammo_decl) {
                eff_decl = *(const uint8_t *const *)((const uint8_t *)w + 0x1898u + (size_t)fire_mode * 400u);
                if (!eff_decl) eff_decl = (fire_mode == 1) ? *(const uint8_t *const *)(base_decl + 0x480u) : base_decl;
                no_cache = eff_decl ? (eff_decl[SH_DECL_WEAPON_NO_CACHE_OFF] != 0) : 1;
                hide_warn = eff_decl ? (eff_decl[SH_DECL_WEAPON_HIDE_WARN_OFF] != 0) : 0;
                low_warn = *(const int *)(ammo_decl + SH_DECL_AMMO_LOW_WARN_OFF);
                (void)ammo_item_read(clip, &clip_count, NULL);
                if (!no_cache && g_fn_inv_find_by_decl) {
                    void *res = g_fn_inv_find_by_decl(inv, ammo_decl);
                    if (res && res != clip) (void)ammo_item_read(res, &reserve_count, NULL);
                }
            }
            slots[slot_idx].ammo_count = sh_weapon_wheel_compute_ammo(raw_uses, clip && ammo_decl, no_cache,
                                                                      clip_count, reserve_count,
                                                                      low_warn, hide_warn, &low_flag, &empty_flag);
            slots[slot_idx].weapon_decl = base_decl;
            slots[slot_idx].master_decl = base_decl;
            slots[slot_idx].uses_ammo = (uint8_t)slot_uses;
            slots[slot_idx].low_ammo = low_flag;
            slots[slot_idx].out_of_ammo = empty_flag;
            slots[slot_idx].owned = 1;
        }
    } __except (av_only(GetExceptionCode())) {
    }
}

/* Bug 1 companion: Gamepad QuickFlip reads the populated player->hudInfo.weaponSelector
 * instead of walking player->masterWeaponList directly. */
static uint8_t detour_weapon_select_quick_flip(void *menu, const float *stick)
{
    if (menu && stick && g_qf_get_handler && g_qf_get_player && g_qf_get_wedge && g_qf_select_decl && g_qf_deadzone) {
        int handled = 0;
        uint8_t result = 0;
        __try {
            void *handler = *(void *const *)((const uint8_t *)menu + 0x18u);
            void *player;
            int wedge1, num_weapons, page;
            const uint8_t *hud_info;
            const void *wdecl;
            if (!handler) handler = g_qf_get_handler(*(void *const *)((const uint8_t *)menu + 0x20u));
            if (!handler) return 0;
            player = g_qf_get_player(handler);
            if (!player) return 0;
            wedge1 = g_qf_get_wedge(menu, stick[0], stick[1], *g_qf_deadzone);
            if (wedge1 < 1 || wedge1 > 8) return 0;
            hud_info = (const uint8_t *)player + SH_PLAYER_HUD_INFO_OFF;
            num_weapons = *(const int *)(hud_info + SH_HUD_WEAPON_SEL_NUM_OFF);
            if (num_weapons > 0 && num_weapons <= SH_HUD_WEAPON_SEL_MAX) {
                page = *(const int *)((const uint8_t *)menu + SH_MENU_WEAPON_SEL_PAGE_OFF);
                wdecl = sh_weapon_wheel_resolve_wedge((const sh_wheel_slot *)(hud_info + SH_HUD_WEAPON_SEL_SLOTS_OFF),
                                                      num_weapons, page, wedge1 - 1);
                handled = 1;
                if (wdecl) {
                    g_qf_select_decl(player, wdecl, 1, 0);
                    result = 1;
                }
            }
        } __except (av_only(GetExceptionCode())) {
            handled = 0;
        }
        if (handled) return result;
    }
    return ((quick_flip_fn)g_tramp_quick_flip)(menu, stick);
}

/* Bug 2 root fix: idAmmoItem::GetMaxCount returns idWeapon::GetClipSize for a private
 * magazine clip owned by a reloadable weapon (noAmmoCache == 0, sharedAmmoPoolDecl == NULL)
 * while reserve stacks in player->inventory continue returning ammoDecl->maxCount. */
static int detour_ammo_get_max_count(void *item)
{
    int native_max = ((ammo_get_max_fn)g_tramp_ammo_get_max_count)(item);
    if (!item || native_max <= 0 || !g_fn_inv_get_item || !g_fn_clip_size) return native_max;
    __try {
        void *owner, *inv;
        int count;
        if (ammo_item_shared_pool(item)) return native_max;
        owner = *(void *const *)((const uint8_t *)item + SH_AMMO_ITEM_OWNER_PTR_OFF);
        if (!owner || sh_script_api_kind(owner) != SH_SCRIPT_KIND_PLAYER) return native_max;
        inv = player_inventory(owner);
        if (!inv) return native_max;
        count = *(const int *)((const uint8_t *)inv + 8u);
        if (count <= 0) return native_max;
        return sh_weapon_ammo_clip_max_count(item, native_max, inv, count,
                                             g_fn_inv_get_item, item_is_weapon,
                                             g_fn_clip_size, authored_reload_pair);
    } __except (av_only(GetExceptionCode())) {
        return native_max;
    }
}

static int decode_quick_flip_helpers(const uint8_t *fn)
{
    int32_t d1, d2, d3, d4, d5;
    if (!fn) return 0;
    if (fn[SH_WEAP_QF_GET_HANDLER_CALL_OFF] != 0xE8 ||
        fn[SH_WEAP_QF_GET_PLAYER_CALL_OFF] != 0xE8 ||
        fn[SH_WEAP_QF_DEADZONE_LOAD_OFF] != 0xF3 || fn[SH_WEAP_QF_DEADZONE_LOAD_OFF + 1] != 0x0F ||
        fn[SH_WEAP_QF_DEADZONE_LOAD_OFF + 2] != 0x10 || fn[SH_WEAP_QF_DEADZONE_LOAD_OFF + 3] != 0x1D ||
        fn[SH_WEAP_QF_GET_WEDGE_CALL_OFF] != 0xE8 ||
        fn[SH_WEAP_QF_SELECT_DECL_CALL_OFF] != 0xE8)
        return 0;
    memcpy(&d1, fn + SH_WEAP_QF_GET_HANDLER_CALL_OFF + 1, sizeof d1);
    memcpy(&d2, fn + SH_WEAP_QF_GET_PLAYER_CALL_OFF + 1, sizeof d2);
    memcpy(&d3, fn + SH_WEAP_QF_DEADZONE_LOAD_OFF + 4, sizeof d3);
    memcpy(&d4, fn + SH_WEAP_QF_GET_WEDGE_CALL_OFF + 1, sizeof d4);
    memcpy(&d5, fn + SH_WEAP_QF_SELECT_DECL_CALL_OFF + 1, sizeof d5);
    g_qf_get_handler = (qf_get_handler_fn)(fn + SH_WEAP_QF_GET_HANDLER_CALL_OFF + 5 + d1);
    g_qf_get_player  = (qf_get_player_fn)(fn + SH_WEAP_QF_GET_PLAYER_CALL_OFF + 5 + d2);
    g_qf_deadzone    = (const float *)(fn + SH_WEAP_QF_DEADZONE_LOAD_OFF + 8 + d3);
    g_qf_get_wedge   = (qf_get_wedge_fn)(fn + SH_WEAP_QF_GET_WEDGE_CALL_OFF + 5 + d4);
    g_qf_select_decl = (qf_select_decl_fn)(fn + SH_WEAP_QF_SELECT_DECL_CALL_OFF + 5 + d5);
    return 1;
}

void sh_script_weapon_play_begin(void)
{
    AcquireSRWLockExclusive(&g_spread_lock);
    forget_motion_players(NULL);
    ReleaseSRWLockExclusive(&g_spread_lock);
    sh_script_weapon_clear_intro_overrides();
    sh_script_weapon_clear_props();
    if (g_fn_hands_can_zoom && !g_tramp_hands_can_zoom && resolve_loop_zoom_fields()) {
        g_tramp_hands_can_zoom = hook_prepare((void *)g_fn_hands_can_zoom, (void *)detour_hands_can_zoom,
                                              SH_WEAP_HANDS_CAN_ZOOM_STOLEN);
        if (g_tramp_hands_can_zoom && hook_commit(g_tramp_hands_can_zoom) == B2_PATCH_OK) {
            backend_log("SCRIPTS: hands loop zoom installed");
        } else {
            if (g_tramp_hands_can_zoom) hook_unpatch(g_tramp_hands_can_zoom);
            g_tramp_hands_can_zoom = NULL;
            backend_log("SCRIPTS: hands loop zoom unavailable");
        }
    }

    if (g_intro_hooks_attempted) return;
    g_intro_hooks_attempted = 1;
    install_pickup_slots();

    if (g_fn_reload_for_mode && g_fn_reload_amount && g_fn_clip_size && g_fn_inv_find_by_decl) {
        g_tramp_reload = hook_prepare((void *)g_fn_reload_for_mode, (void *)detour_reload_for_mode, SH_WEAP_RELOAD_STOLEN);
        if (g_tramp_reload && hook_commit(g_tramp_reload) == B2_PATCH_OK) {
            backend_log("SCRIPTS: weapon ReloadForFireMode hook installed");
        } else {
            backend_log("SCRIPTS: weapon ReloadForFireMode hook failed");
            if (g_tramp_reload) hook_unpatch(g_tramp_reload);
            g_tramp_reload = NULL;
        }
    }

    if (g_tramp_reload && g_fn_switch_on_empty && g_fn_queue_reload) {
        g_tramp_switch_on_empty = hook_prepare_relative_call((void *)g_fn_switch_on_empty, (void *)detour_switch_on_empty,
                                                             SH_WEAP_SWITCH_EMPTY_STOLEN, SH_WEAP_SWITCH_EMPTY_CALL_OFF);
        if (g_tramp_switch_on_empty && hook_commit(g_tramp_switch_on_empty) == B2_PATCH_OK) {
            backend_log("SCRIPTS: magazine empty-switch reload installed");
        } else {
            if (g_tramp_switch_on_empty) hook_unpatch(g_tramp_switch_on_empty);
            g_tramp_switch_on_empty = NULL;
            backend_log("SCRIPTS: magazine empty-switch reload unavailable");
        }
    }

    if (g_tramp_switch_on_empty && g_update_reserve_return && g_fn_wep_get_ammo_item) {
        g_tramp_update_reserve = hook_prepare((void *)g_fn_wep_get_ammo_item, (void *)detour_get_ammo_item,
                                              SH_WEAP_GET_AMMO_ITEM_STOLEN);
        if (g_tramp_update_reserve && hook_commit(g_tramp_update_reserve) == B2_PATCH_OK) {
            backend_log("SCRIPTS: active magazine reserve lookup installed");
        } else {
            if (g_tramp_update_reserve) hook_unpatch(g_tramp_update_reserve);
            g_tramp_update_reserve = NULL;
            backend_log("SCRIPTS: active magazine reserve lookup unavailable");
        }
    }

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
    if (g_fn_hud_update_info && g_fn_inv_get_item) {
        g_tramp_hud_update_info = hook_prepare((void *)g_fn_hud_update_info,
                                               (void *)detour_player_hud_update_info,
                                               SH_WEAP_HUD_UPDATE_STOLEN);
        if (g_tramp_hud_update_info && hook_commit(g_tramp_hud_update_info) == B2_PATCH_OK) {
            backend_log("SCRIPTS: custom weapon wheel UpdateHudInfo hook installed");
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "SCRIPTS: custom weapon wheel UpdateHudInfo hook failed (%s)", hook_last_failure());
            backend_log(msg);
            if (g_tramp_hud_update_info) {
                hook_unpatch(g_tramp_hud_update_info);
                g_tramp_hud_update_info = NULL;
            }
        }
    }
    if (g_fn_quick_flip && g_qf_select_decl) {
        g_tramp_quick_flip = hook_prepare((void *)g_fn_quick_flip,
                                          (void *)detour_weapon_select_quick_flip,
                                          SH_WEAP_QUICK_FLIP_STOLEN);
        if (g_tramp_quick_flip && hook_commit(g_tramp_quick_flip) == B2_PATCH_OK) {
            backend_log("SCRIPTS: custom weapon wheel QuickFlip hook installed");
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "SCRIPTS: custom weapon wheel QuickFlip hook failed (%s)", hook_last_failure());
            backend_log(msg);
            if (g_tramp_quick_flip) {
                hook_unpatch(g_tramp_quick_flip);
                g_tramp_quick_flip = NULL;
            }
        }
    }
    if (g_fn_ammo_get_max_count && g_fn_inv_get_item && g_fn_clip_size) {
        g_tramp_ammo_get_max_count = hook_prepare_relative_call((void *)g_fn_ammo_get_max_count,
                                                                (void *)detour_ammo_get_max_count,
                                                                SH_WEAP_AMMO_MAX_STOLEN,
                                                                SH_WEAP_AMMO_MAX_CALL_OFF);
        if (g_tramp_ammo_get_max_count && hook_commit(g_tramp_ammo_get_max_count) == B2_PATCH_OK) {
            backend_log("SCRIPTS: magazine clip idAmmoItem::GetMaxCount hook installed");
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "SCRIPTS: magazine clip idAmmoItem::GetMaxCount hook failed (%s)", hook_last_failure());
            backend_log(msg);
            if (g_tramp_ammo_get_max_count) {
                hook_unpatch(g_tramp_ammo_get_max_count);
                g_tramp_ammo_get_max_count = NULL;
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

static void detour_apply_weapon_custom(void *player, void *model, const void *decl_ptr, uint8_t mark_dirty)
{
    apply_weapon_custom_fn orig = (apply_weapon_custom_fn)g_tramp_apply_weapon_custom;
    if (orig) orig(player, model, decl_ptr, mark_dirty);
    if (!player || !model || InterlockedCompareExchange(&g_weap_parm_active, 0, 0) <= 0) return;
    {
        weap_parm_override local[WEAP_PARM_OVERRIDE_MAX];
        int i, n = 0;
        uint8_t *hands = player_hands_ptr(player);
        if (!hands) return;
        AcquireSRWLockShared(&g_weap_parm_lock);
        for (i = 0; i < g_weap_parm_override_count && n < WEAP_PARM_OVERRIDE_MAX; i++) {
            if (g_weap_parm_overrides[i].player == player) {
                local[n++] = g_weap_parm_overrides[i];
            }
        }
        ReleaseSRWLockShared(&g_weap_parm_lock);
        for (i = 0; i < n; i++) {
            void *slot_model = NULL;
            __try {
                slot_model = hands_slot_render_model(hands, local[i].slot);
            } __except (av_only(GetExceptionCode())) {
                slot_model = NULL;
            }
            if (slot_model == model) {
                (void)sh_script_bind_set_model_parm(model, local[i].parm_name, local[i].v);
            }
        }
    }
}

static void want_apply_custom_hook(void)
{
    if (g_apply_custom_hooked || !g_fn_apply_weapon_custom) return;
    g_tramp_apply_weapon_custom = hook_prepare((void *)g_fn_apply_weapon_custom,
                                               (void *)detour_apply_weapon_custom,
                                               SH_WEAP_APPLY_CUSTOM_STOLEN);
    if (g_tramp_apply_weapon_custom && hook_commit(g_tramp_apply_weapon_custom) == B2_PATCH_OK) {
        g_apply_custom_hooked = 1;
        backend_log("SCRIPTS: weapon customization render-parm replay hook installed");
    } else if (g_tramp_apply_weapon_custom) {
        hook_unpatch(g_tramp_apply_weapon_custom);
        g_tramp_apply_weapon_custom = NULL;
    }
}

static int we_weapon_set_render_parm(void *player, int slot, const char *parm_name, const float v[4])
{
    uint8_t *hands = player_hands_ptr(player);
    void *model = NULL;
    int ok = 0;
    if (!hands || !parm_name || !parm_name[0] || !v) return 0;
    want_apply_custom_hook();
    __try {
        model = hands_slot_render_model(hands, slot);
    } __except (av_only(GetExceptionCode())) {
        model = NULL;
    }
    if (model) {
        ok = sh_script_bind_set_model_parm(model, parm_name, v);
        if (ok) record_weapon_parm_override(player, slot, parm_name, v);
    }
    return ok;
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
    we_retime_weapon_zoom,
    we_remove_weapon,
    we_has_weapon,
    we_weapons,
    we_set_weapon_ammo_for,
    we_has_perk,
    we_perk_active,
    we_weapon_spin_impulse,
    we_weapon_magazine,
    we_weapon_set_render_parm
};

typedef unsigned char (*node_length_fn)(void *, int, int, short, const char *, const char *, int, int *);
typedef short *(*web_named_index_fn)(void *, short *, const char *);
typedef short *(*web_node_index_fn)(void *, short *, short, short);
static node_length_fn g_cook_length;
static web_named_index_fn g_cook_subweb, g_cook_state;
static web_node_index_fn g_cook_node;
static const uint8_t *g_cook_return;

/* idHands initializes the cook rate before the inventory owns any throwable.
 * A missing optional state has zero duration. An authored but invalid clip
 * goes through the normal diagnostic path in GetNodeAnimLength. */
static unsigned char cook_length(void *anim, int time, int rate, short requested, const char *subweb,
                                 const char *state, int leaf, int *length)
{
    if (_ReturnAddress() == g_cook_return && length && subweb && state && !strcmp(state, "throwcookinto")) {
        const uint8_t *decl = *(const uint8_t *const *)((const uint8_t *)anim + 0x310);
        short sub = -1, global = -1, node = -1;
        if (decl && *g_cook_subweb((void *)decl, &sub, subweb) >= 0) {
            g_cook_state((void *)decl, &global, state);
            if (global >= 0) g_cook_node((void *)decl, &node, sub, global);
            if (node < 0) goto optional;
            if (node < *(const int *)(decl + 0x60)) {
                const uint8_t *n = (*(const uint8_t *const *const *)(decl + 0x58))[node];
                if (n) {
                    const sh_cook_model *models = *(const sh_cook_model *const *)(n + 0x38);
                    int count = *(const int *)(n + 0x40);
                    int chosen = sh_weapon_cook_model(models, count, requested);
                    if (chosen == -1) goto optional;
                    if (chosen >= 0) requested = (short)chosen;
                }
            }
        }
    }
    return g_cook_length(anim, time, rate, requested, subweb, state, leaf, length);
optional:
    length[0] = length[1] = 0;
    length[2] = 1;
    return 1;
}

int sh_script_weapon_install_cook_duration(const uint8_t *module_base)
{
    sig_result length, site, sub, state, node;
    int32_t displacement;
    const uint8_t *call;
    if (g_cook_length) return hook_is_installed((void *)g_cook_length);
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_COOK_NODE_LENGTH], &length) != SIG_OK ||
        sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_COOK_CALL], &site) != SIG_OK ||
        sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_WEB_SUBWEB_INDEX], &sub) != SIG_OK ||
        sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_WEB_STATE_INDEX], &state) != SIG_OK ||
        sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_WEB_NODE_INDEX], &node) != SIG_OK)
        return 0;
    call = (const uint8_t *)site.addr;
    memcpy(&displacement, call + 1, sizeof displacement);
    if (call + 5 + displacement != (const uint8_t *)length.addr) return 0;
    g_cook_return = call + 5;
    g_cook_subweb = (web_named_index_fn)sub.addr;
    g_cook_state = (web_named_index_fn)state.addr;
    g_cook_node = (web_node_index_fn)node.addr;
    g_cook_length = (node_length_fn)hook_prepare((void *)length.addr, cook_length, 16);
    if (!g_cook_length) return 0;
    if (hook_commit((void *)g_cook_length) == B2_PATCH_OK) return 1;
    if (hook_unpatch((void *)g_cook_length)) g_cook_length = NULL;
    return 0;
}

typedef void *(*level_stats_find_or_add_fn)(void *level_stats, const void *weapon_decl);
static level_stats_find_or_add_fn g_orig_level_stats_find_or_add;
static sh_weapon_stats_resize_fn  g_fn_level_stats_resize;

static void *detour_level_stats_find_or_add(void *level_stats, const void *weapon_decl)
{
    if (level_stats && weapon_decl && g_fn_level_stats_resize) {
        __try {
            (void)sh_weapon_level_stats_prepare_grow(level_stats, weapon_decl, g_fn_level_stats_resize);
        } __except (av_only(GetExceptionCode())) { }
    }
    return g_orig_level_stats_find_or_add(level_stats, weapon_decl);
}

int sh_script_weapon_install_level_stats_growth(const uint8_t *module_base)
{
    sig_result r;
    const uint8_t *resize_addr = NULL;
    void *tramp;
    if (g_orig_level_stats_find_or_add)
        return hook_is_installed((void *)g_orig_level_stats_find_or_add);
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_LEVEL_STATS_FIND_OR_ADD], &r) != SIG_OK || !r.addr)
        return 0;
    if (!sh_weapon_decode_level_stats_resize((const uint8_t *)r.addr, &resize_addr) || !resize_addr)
        return 0;
    g_fn_level_stats_resize = (sh_weapon_stats_resize_fn)resize_addr;
    tramp = hook_prepare((void *)r.addr, (void *)detour_level_stats_find_or_add, SH_WEAP_LEVEL_STATS_STOLEN);
    if (!tramp) return 0;
    g_orig_level_stats_find_or_add = (level_stats_find_or_add_fn)tramp;
    if (hook_commit(tramp) == B2_PATCH_OK) {
        backend_log("SCRIPTS: weapon level-stats growth hook installed");
        return 1;
    }
    if (hook_unpatch(tramp)) g_orig_level_stats_find_or_add = NULL;
    return 0;
}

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
        g_fn_inv_find_by_decl = (sh_weapon_find_item_fn)r.addr;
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
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_SELECT_WEAPON_INSTANTLY], &r) == SIG_OK)
        g_fn_hands_select_instantly = (hands_select_instantly_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_PLAYER_ON_WEAPON_SELECTED], &r) == SIG_OK)
        g_fn_player_on_weapon_selected = (player_on_weapon_selected_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_APPLY_WEAPON_CUSTOMIZATION], &r) == SIG_OK)
        g_fn_apply_weapon_custom = (apply_weapon_custom_fn)r.addr;

    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_UPDATE_RESERVE_CALL], &r) == SIG_OK) {
        const uint8_t *call = (const uint8_t *)r.addr;
        int32_t delta;
        if (call[0] == 0xe8) {
            memcpy(&delta, call + 1, sizeof delta);
            if (call + 5 + delta == (const uint8_t *)g_fn_wep_get_ammo_item)
                g_update_reserve_return = call + 5;
        }
    }
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_SWITCH_ON_EMPTY], &r) == SIG_OK)
        g_fn_switch_on_empty = (hands_switch_on_empty_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_QUEUE_RELOAD], &r) == SIG_OK)
        g_fn_queue_reload = (hands_queue_reload_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_GET_CLIP_SIZE], &r) == SIG_OK)
        g_fn_clip_size = (sh_weapon_clip_size_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_RELOAD_FOR_MODE], &r) == SIG_OK)
        g_fn_reload_for_mode = (sh_weapon_reload_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_AMMO_PER_RELOAD], &r) == SIG_OK)
        g_fn_reload_amount = (sh_weapon_reload_amount_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_TRACER_MANAGER_ADD], &r) == SIG_OK)
        g_tracer_manager_target = (void *)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_RENDER_TRACER_ADD], &r) == SIG_OK)
        g_render_tracer_target = (void *)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_PICKUP_VTABLE], &r) == SIG_OK)
        g_pickup_vtable = (void **)(r.addr + 7 + *(const int32_t *)(r.addr + 3));
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_HANDS_CAN_ZOOM], &r) == SIG_OK)
        g_fn_hands_can_zoom = (hands_can_zoom_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_PLAYER_SPREAD], &r) == SIG_OK)
        g_spread_target = (void *)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_UPDATE_SPREAD], &r) == SIG_OK)
        g_update_spread_target = (void *)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_PLAYER_HUD_UPDATE_INFO], &r) == SIG_OK)
        g_fn_hud_update_info = (hud_update_info_fn)r.addr;
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_WEAPON_SELECT_QUICK_FLIP], &r) == SIG_OK) {
        if (decode_quick_flip_helpers((const uint8_t *)r.addr))
            g_fn_quick_flip = (quick_flip_fn)r.addr;
    }
    if (sig_resolve_one(module_base, &SH_WEAPON_SIGNATURES[SH_WEAP_SIG_AMMO_GET_MAX_COUNT], &r) == SIG_OK)
        g_fn_ammo_get_max_count = (ammo_get_max_fn)r.addr;
    sh_script_weapon_set_engine(&k_weap_engine);
    sh_script_weapon_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_DEPLOY, want_select_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_HOLSTER, want_select_hook);
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_WEAPON_FIRE, want_fire_hook);
    return (g_fn_select && g_fn_init_for_fire) ? 1 : 0;
}

#endif /* SH_SCRIPT_PURE */
