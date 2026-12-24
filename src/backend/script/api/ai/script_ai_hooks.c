/* script_ai_hooks.c -- DOOM 2016 engine side and detours for AI mod script calls
 * (build 13954591, Vulkan and OpenGL). Pure tables/math live in script_ai_state.c;
 * Lua bindings live in script_api_ai.c.
 *
 * Engine paths (VK / GL):
 *   commands      the catalogue events, via ProcessEventArgs (VK 0x140B47350 / GL 0x140B46940)
 *   park          IsRunningScript (VK 0x14042FBC0 / GL 0x14042EE60) detoured; release marks the slot
 *   anim_variable the anim web's set-variable-by-name (VK 0x14170A950 / GL 0x14170B3C0), animator at ai+0x222B8
 *   enemy         idEntityPtr at ai+0x25050, resolved by VK 0x1403935E0 / GL 0x140392E10
 *   awareness     GetAwareness(ai+0x29A88, entity) VK 0x1404A9E30 / GL 0x1404A85B0
 *   sight         the isEntityVisible event; can_see adds the last-seen time (VK 0x1404AA3E0) and a world trace
 *   move status   *(*(ai+0x23198)+0xD20), as Shared_MoveDone (VK 0x1403D7DF0) reads it; >= 5 is failed
 *   path          the move FSM's path query (VK 0x140515300 / GL 0x140514030): 0 or 1 found, 2 searching, >2 none
 *   trigger       the weapon's trigger word (weapon +0x8F8 + 4 * [+0x8D4], 0 = pulled)
 *   recoil        the float at ai+0x24EB0, multiplied into the recoil animator's weight (VK 0x1403D9300)
 *   weapon_ready  the weapon holder's next-pull time against the game clock (VK 0x1404439D0)
 *   aim_point     the set-focus-to-position of ae_selectAimFocusPoint (VK 0x14041BBA0 / GL 0x14041AD60)
 *   animation_fits  the node's animations (VK 0x141712C60) and root motion (VK 0x1415C5290), then traces
 *   path_points   the path query's computed path, read through a detour of the path length
 *                 (VK 0x14050EA60 / GL 0x14050D790)
 *   monster_type  the getMonsterType event (VK 0x14040D070)
 *   pain_string   the pain request's string (VK 0x1403F5440 / GL 0x1403F4920), swapped for a stub
 *   block_pain    a detour of the threat table's row check (VK 0x1406E08D0 / GL 0x1406DFD00)
 *   wound_damage_counts  a detour of idGoreComponent::DamageActivatesWound (VK 0x1408FC8E0 / GL 0x1408FB910) */
#ifndef SH_SCRIPT_PURE
#include <windows.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../../common/text.h"
#include "script_api_ai_internal.h"
#include "script_wound_spheres.h"
#include "../../script_sdk.h"
#include "../../script_runtime.h"
#include "../render/script_api_combat.h"

/* ======================================================= the engine side */
#include <windows.h>
#include "../../../backend_log.h"
#include "../../../engine_build.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../../typeinfo.h"
#include "../../../cheatkeep.h"
#include "../../script_api_reflect.h"
#include "../../script_reflect.h"
#include "../../script_hooks.h"
#include "../../script_api_common.h"

/* idAI2's idTypeInfo (the address its GetType returns: VK vtable
 * 0x142035B30 slot 0 = 0x140391970, GL 0x14204F900 slot 0 = 0x140391240). */
#define AI_IDAI2_TYPEINFO_RVA     SH_RVA(0x5CF7A90u, 0x45FD110u)

typedef void *(*ai_vfn0)(void *self);
typedef void *(*ai_vfn_int)(void *self, int i);
typedef uint64_t (*ai_irs_fn)(void *ai);
typedef int (*ai_awareness_fn)(void *perception, void *entity);
#include "ai_target.h"

typedef void *(*ai_ptr_get_fn)(void *entity_ptr);
typedef void *(*ai_path_key_fn)(void *ai, int index, const char *name);
typedef int (*ai_path_query_fn)(void *move_fsm, void *query, const float *goal, float nav_tolerance,
                                float *out_reachable, float *out_length, uint8_t flag);

static uint8_t          *g_base;
static int32_t rel32_at(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static ai_irs_fn         g_irs_target;
static ai_irs_fn         g_irs_orig;
static ai_awareness_fn   g_get_awareness;
static ai_ptr_get_fn     g_ptr_get;
static void *(*g_weapon_in_slot)(void *ai, int slot);         /* the weapon in an equipSlot_t, or NULL */
static void *(*g_inventory_item)(void *list, int index);      /* the inventory list's item, or NULL */
static ai_path_key_fn    g_path_key;
static ai_path_query_fn  g_path_query;
static const uint64_t   *g_path_global;
static const uint8_t    *g_ai2_type;
static int               g_detour_failed;

static void ai_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) backend_log(line);
    free(line);
}

/* A catalogue event through the shared event helper (script_api_common.h),
 * which finds it by name and checks its arguments against the game's. */
static int e_event(void *ent, int ev, const sh_ai_arg *args, int n, double *ret)
{
    sh_script_earg a[SH_SCRIPT_EVENT_ARGS], r;
    int i;
    if (ev < 0 || ev >= SH_AI_EV_COUNT || n > SH_SCRIPT_EVENT_ARGS || !ent) return 0;
    for (i = 0; i < n; i++) {
        const sh_ai_arg *s = &args[i];
        switch (s->type) {
        case 'i': case 'b': a[i] = sh_script_earg_int(s->i); break;   /* the engine copies a bool as 'i' */
        case 'f': a[i] = sh_script_earg_float(s->f); break;
        case 'v': a[i] = sh_script_earg_vec(s->v); break;
        case 's': case '1': a[i] = sh_script_earg_text(s->type, s->s); break;
        case '4': a[i] = sh_script_earg_no_anim(); break;
        case 'e': a[i] = sh_script_earg_entity(s->ent); break;
        default: return 0;
        }
    }
    if (!sh_script_api_event(ent, SH_AI_EVENTS[ev].name, a, n, ret ? &r : NULL)) return 0;
    if (ret) {
        if (r.type == 'f') *ret = r.f;
        else if (r.type == 'b') *ret = (r.i & 0xff) != 0;
        else *ret = r.i;
    }
    return 1;
}

static void *e_entity(sh_script_handle h) { return sh_script_handle_entity(h); }

static uint32_t spawn_id_of(void *entity)
{
    uint8_t *gm = (uint8_t *)sh_entity_gamemgr();
    uint32_t id = SH_SCRIPT_SPAWN_ID_NONE;
    if (!gm || !entity) return id;
    __try {
        int num = *(const int *)((const uint8_t *)entity + SH_SCRIPT_ENT_NUMBER);
        if (num >= 0 && num < SH_SCRIPT_ENT_NUMBER_WORLD)
            id = *(const uint32_t *)(gm + SH_SCRIPT_GAME_SPAWN_IDS + (size_t)num * 4);
    } __except (sh_ai_av_only(GetExceptionCode())) { id = SH_SCRIPT_SPAWN_ID_NONE; }
    return id;
}

static sh_script_handle e_handle_of(void *entity)
{
    uint32_t id = spawn_id_of(entity);
    sh_script_handle h;
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    h = sh_script_handles_find(id, NULL);
    return h ? h : sh_script_handles_ref(id);
}

static int e_is_ai(void *entity)
{
    ai_vfn0 get_type = (ai_vfn0)sh_ai_vfn(entity, 0);
    int ok = 0;
    if (!get_type || !g_ai2_type) return 0;
    __try {
        const uint8_t *t = (const uint8_t *)get_type(entity);
        int num = *(const int *)(t + SH_AI_TYPE_NUM);
        int lo = *(const int *)(g_ai2_type + SH_AI_TYPE_NUM), hi = *(const int *)(g_ai2_type + SH_AI_TYPE_NUM + 4);
        ok = lo <= hi && num >= lo && num <= hi;
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

const char *sh_script_ai_behavior(void *entity)
{
    if (!e_is_ai(entity)) return NULL;
    __try {
        const uint8_t *decl = *(const uint8_t *const *)((const uint8_t *)entity + SH_AI_OFF_BEHAVIOR_DECL);
        return decl ? *(const char *const *)(decl + 8) : NULL;
    } __except (sh_ai_av_only(GetExceptionCode())) { return NULL; }
}

static int e_origin(void *entity, float out[3])
{
    int ok = 0;
    __try {
        void *phys = *(void **)((uint8_t *)entity + SH_AI_OFF_PHYSICS);
        ai_vfn_int f = (ai_vfn_int)sh_ai_vfn(phys, SH_AI_VSLOT_ORIGIN);
        const float *o = f ? (const float *)f(phys, 0) : NULL;
        if (o) { out[0] = o[0]; out[1] = o[1]; out[2] = o[2]; ok = 1; }
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_yaw(void *entity, float *deg)
{
    int ok = 0;
    __try {
        void *phys = *(void **)((uint8_t *)entity + SH_AI_OFF_PHYSICS);
        ai_vfn_int f = (ai_vfn_int)sh_ai_vfn(phys, SH_AI_VSLOT_AXIS);
        const float *m = f ? (const float *)f(phys, 0) : NULL;   /* idMat3: row 0 is forward */
        if (m) { *deg = (float)(atan2(m[1], m[0]) * 180.0 / AI_PI); ok = 1; }
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* The demon's enemy as DOOM's own target queries see it: a player with noTarget on is no target
 * (cheatkeep.h sh_player_flags_no_target), though the enemy field still names it. */
static void *e_enemy(void *ai)
{
    void *e = NULL;
    uint8_t flags = 0;
    if (!g_ptr_get) return NULL;
    __try { e = g_ptr_get((uint8_t *)ai + SH_AI_OFF_ENEMY); }
    __except (sh_ai_av_only(GetExceptionCode())) { e = NULL; }
    if (e && sh_script_api_kind(e) == SH_SCRIPT_KIND_PLAYER) {
        __try { flags = *((const uint8_t *)e + SH_PLAYER_CHEAT_FLAGS_OFF); }
        __except (sh_ai_av_only(GetExceptionCode())) { flags = 0; }
        if (sh_player_flags_no_target(flags)) return NULL;
    }
    return e;
}

static int e_awareness(void *ai, void *target)
{
    int v = -1;
    if (!g_get_awareness || !target) return -1;
    __try { v = g_get_awareness((uint8_t *)ai + SH_AI_OFF_PERCEPTION, target); }
    __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The senses' relation table (script_api_ai.h, SH_AI_REL_*), rows whose entity is gone left out. */
static int e_relations(void *ai, sh_ai_relation *out, int cap)
{
    const uint8_t *senses = (const uint8_t *)ai + SH_AI_OFF_PERCEPTION, *rows = NULL;
    int count = 0, i, n = 0;
    if (!g_ptr_get || !out || cap <= 0) return -1;
    __try {
        rows = *(const uint8_t * const *)(senses + SH_AI_REL_ROWS);
        count = *(const int *)(senses + SH_AI_REL_COUNT);
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    if (count < 0 || count > 4096 || (count && !rows)) return -1;
    for (i = 0; i < count && n < cap; i++) {
        const uint8_t *row = rows + (size_t)i * SH_AI_REL_SIZE;
        sh_ai_relation r;
        uint32_t word = 0;
        memset(&r, 0, sizeof r);
        __try {
            word = *(const uint32_t *)(row + SH_AI_REL_WORD);
            r.respect = *(const int *)(row + SH_AI_REL_RESPECT);
            r.emotion = *(const int *)(row + SH_AI_REL_EMOTION);
            r.entity = g_ptr_get((void *)(row + SH_AI_REL_ENTITY));
        } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
        if (!r.entity) continue;
        r.unlimited = word == SH_AI_REL_NO_ENTITY;
        if (sh_script_api_kind(r.entity) == SH_SCRIPT_KIND_PLAYER)
            r.player_life = *(const int *)((const uint8_t *)r.entity + SH_AI_PLAYER_LIFE);
        out[n++] = r;
    }
    return n;
}

/* The actor's off-limits flag through the getter in its vtable (script_api_ai.h, SH_AI_VSLOT_OFF_LIMITS). */
static int e_off_limits(void *actor)
{
    const uint8_t *fn = NULL;
    uint8_t code[8], v = 0;
    int kind = sh_script_api_kind(actor);
    if (kind != SH_SCRIPT_KIND_AI && kind != SH_SCRIPT_KIND_PLAYER) return -1;
    __try {
        fn = (*(const uint8_t * const * const *)actor)[SH_AI_VSLOT_OFF_LIMITS / 8];
        memcpy(code, fn, sizeof code);
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    if (!sh_ai_off_limits_getter(code)) return -1;
    __try { v = *((const uint8_t *)actor + SH_AI_OFF_OFF_LIMITS); }
    __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    return v != 0;
}

static int e_move_status(void *ai)
{
    int v = -1;
    __try {
        const uint8_t *fsm = *(const uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_MOVE_FSM);
        if (fsm) v = *(const int *)(fsm + SH_AI_OFF_MOVE_STATUS);
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The hand the game fires the demon's weapon from: vtable +0xB20, its
 * aibehavior decl's weaponSlot. */
static int e_weapon_hand(void *ai)
{
    typedef int (*ai_hand_fn)(void *self);
    ai_hand_fn f = (ai_hand_fn)sh_ai_vfn(ai, SH_AI_VSLOT_WEAPON_HAND);
    int v = -1;
    if (!f) return -1;
    __try { v = f(ai); } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The weapon in `hand` (an equipSlot_t), as the engine's own per-hand reads
 * take it; NULL when that hand holds none. */
static uint8_t *weapon_in(void *ai, int hand)
{
    uint8_t *w = NULL;
    if (!g_weapon_in_slot) return NULL;
    __try { w = (uint8_t *)g_weapon_in_slot(ai, hand); } __except (sh_ai_av_only(GetExceptionCode())) { w = NULL; }
    return w;
}

static int e_item(void *ai, int index, char *decl, size_t cap, int *hand)
{
    typedef void *(*ai_list_fn)(void *self);
    ai_list_fn f = (ai_list_fn)sh_ai_vfn(ai, SH_AI_VSLOT_INVENTORY);
    int v = -1;
    if (!f || !g_inventory_item || !decl || !cap) return -1;
    decl[0] = 0;
    __try {
        void *list = f(ai);
        const uint8_t *item, *d;
        const char *name;
        if (!list) return -1;
        if (index >= *(const int *)((const uint8_t *)list + 8)) return 0;
        item = (const uint8_t *)g_inventory_item(list, index);
        d = item ? *(const uint8_t * const *)(item + SH_AI_ITEM_DECL) : NULL;
        name = d ? *(const char * const *)(d + 8) : NULL;
        if (!name) return -1;
        strncpy_s(decl, cap, name, _TRUNCATE);
        if (hand) *hand = *(const int *)(d + SH_AI_DECL_EQUIP_SLOT);
        v = 1;
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_held(void *ai, int hand, char *decl, size_t cap)
{
    uint8_t *w = weapon_in(ai, hand);
    int v = 0;
    if (!decl || !cap) return -1;
    decl[0] = 0;
    if (!w) return 0;
    __try {
        const uint8_t *d = *(const uint8_t * const *)(w + SH_AI_ITEM_DECL);
        const char *name = d ? *(const char * const *)(d + 8) : NULL;
        if (name) { strncpy_s(decl, cap, name, _TRUNCATE); v = 1; }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The demon's temp memory read whole (its 256 key pointers, each key's text copied while it is readable), then
 * sh_ai_order_find. The keys are interned GAME_STRINGs the engine never frees. */
static int e_snapmap_order(void *ai, sh_ai_order *out)
{
    static char text[SH_AI_TEMP_SLOTS][32];
    const char *keys[SH_AI_TEMP_SLOTS];
    uint32_t values[SH_AI_TEMP_SLOTS];
    int i, ok = 1;
    __try {
        const uint8_t *mem = (const uint8_t *)ai + SH_AI_OFF_TEMP_MEMORY;
        memcpy(values, mem, sizeof values);
        for (i = 0; i < SH_AI_TEMP_SLOTS; ++i) {
            const char *k = *(const char * const *)(mem + SH_AI_TEMP_KEYS + (size_t)i * 8);
            keys[i] = NULL;
            /* only keys that begin like an order are copied (the rest are other states' entries) */
            if (k && k[0] == 's' && !strncmp(k, "snapmap_force", 13)) {
                strncpy_s(text[i], sizeof text[i], k, _TRUNCATE);
                keys[i] = text[i];
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    if (!ok) return -1;
    return sh_ai_order_find(keys, values, SH_AI_TEMP_SLOTS, out);
}

static int e_trigger_state(void *ai, int hand)
{
    int v = -1;
    uint8_t *w = weapon_in(ai, hand);
    __try {
        if (w) {
            int slot = *(const int *)(w + SH_AI_OFF_WEAPON_SLOT);
            if (slot >= 0 && slot < 4) v = *(const int *)(w + SH_AI_OFF_WEAPON_TRIGGER + 4 * slot) == 0;
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The engine's fire control (at ai +0x22278), the aim focus and the muzzle test's inputs (script_api_ai.h paths). */
static int e_fire_modes(void *ai, int *state, int *anim)
{
    int v = -1;
    __try {
        const uint8_t *fc = *(const uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_WEAPON_HOLDER);
        if (fc) {
            *state = *(const int *)(fc + SH_AI_FC_MODE_STATE);
            *anim = *(const int *)(fc + SH_AI_FC_MODE_ANIM);
            v = 1;
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_focus_state(void *ai, sh_ai_focus_state *out)
{
    int v = -1;
    __try {
        const uint8_t *a = (const uint8_t *)ai;
        const uint8_t *fc = *(const uint8_t * const *)(a + SH_AI_OFF_WEAPON_HOLDER);
        out->valid = a[SH_AI_OFF_FOCUS_VALID] != 0;
        memcpy(out->point, a + SH_AI_OFF_FOCUS_FINAL, 12);
        out->radius = *(const float *)(a + SH_AI_OFF_FOCUS_RADIUS);
        out->precision = *(const int *)(a + SH_AI_OFF_FOCUS_PRECISION);
        out->tracking = a[SH_AI_OFF_FOCUS_TRACKING] != 0;
        out->body_rotation = a[SH_AI_OFF_FOCUS_BODY_ROT] != 0;
        out->require_muzzle = fc ? fc[SH_AI_FC_REQUIRE_MUZZLE] != 0 : -1;
        v = 1;
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The engine's muzzle test (ai, weights, weapon) -> its bool in al. */
static uint64_t (*g_muzzle)(void *ai, int mode, void *weapon);
static void (*g_clear_move)(void *anim_fsm, int result_code);
static void (*g_reset_motion_correction)(void *anim_fsm);

static int e_on_ground(void *ai)
{
    __try {
        const uint8_t *physics = *(const uint8_t *const *)((const uint8_t *)ai + SH_AI_OFF_PHYSICS);
        if (physics == (const uint8_t *)ai + SH_AI_PHYSICS_OBJECT)
            return physics[SH_AI_PHYSICS_ON_GROUND] != 0;
    } __except (sh_ai_av_only(GetExceptionCode())) {}
    return -1;
}

static int e_reset_motion_correction(void *ai)
{
    int ok = 0;
    __try {
        void *fsm = *(void *const *)((const uint8_t *)ai + SH_AI_OFF_MOVE_FSM);
        if (fsm && *(void *const *)fsm == ai) {
            g_reset_motion_correction(fsm);
            ok = 1;
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_muzzle_test(void *ai, int hand, int mode)
{
    int v = -1;
    uint8_t *w = weapon_in(ai, hand);
    if (!g_muzzle || !w) return -1;
    __try { v = (g_muzzle(ai, mode, w) & 0xFF) != 0; } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_clear_move(void *ai)
{
    int v = -1;
    if (!g_clear_move) return -1;
    __try {
        void *fsm = *(void * const *)((const uint8_t *)ai + SH_AI_OFF_MOVE_FSM);
        if (fsm) { g_clear_move(fsm, 0); v = 1; }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The animWeb command context of a demon (its vtable's accessor). */
static void (*g_cmd_set_wait)(void *ctx, void *handle);
static uint8_t *cmd_ctx(void *ai)
{
    typedef void *(*ai_ctx_fn)(void *self);
    ai_ctx_fn f = (ai_ctx_fn)sh_ai_vfn(ai, SH_AI_VSLOT_CMD_CTX);
    return f ? (uint8_t *)f(ai) : NULL;
}

static int e_step_state(void *ai, sh_ai_step_state *out)
{
    int v = -1;
    __try {
        const uint8_t *fsm = *(const uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_MOVE_FSM);
        const uint8_t *ctx = cmd_ctx(ai);
        if (fsm && ctx) {
            const uint8_t *wait = *(const uint8_t * const *)(ctx + SH_AI_CMDCTX_ACTIVE);
            int status = wait ? *(const int *)(wait + SH_AI_WAIT_STATUS) : -1;
            out->moving = *(const int *)(fsm + SH_AI_FSM_STATE) == SH_AI_FSM_STATE_MOVE;
            out->stage = *(const int *)(fsm + SH_AI_FSM_STAGE);
            out->idle_seconds = *(const float *)(fsm + SH_AI_FSM_IDLE_SECONDS);
            out->waiting = status == SH_AI_AWCMD_WAITING || status == SH_AI_AWCMD_READY;
            out->idle_turn = (*(const int *)(fsm + SH_AI_FSM_MOVE_FLAGS) & SH_AI_FSM_IDLE_TURN_FLAG)
                                 ? *(const int *)(fsm + SH_AI_FSM_IDLE_TURN) : -1;
            v = 1;
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The context's set-active-wait-handle with no handle: the held command gets its done event and the status
 * INTERRUPTED, as when another command takes its place. */
static int e_step_interrupt(void *ai)
{
    int v = -1;
    if (!g_cmd_set_wait) return -1;
    __try {
        uint8_t *ctx = cmd_ctx(ai);
        if (ctx) {
            v = *(void * const *)(ctx + SH_AI_CMDCTX_ACTIVE) != NULL;
            if (v) g_cmd_set_wait(ctx, NULL);
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* The game's spawn inits the gore component unless the behaviour decl's monster type is generic; a mod's demon
 * is generic, so this makes the same call with the same values. */
typedef void (*ai_gore_init_fn)(void *gore, void *ai, void *damage, void *a, void *graph, void *b, void *c);
static ai_gore_init_fn g_gore_init;
static const int32_t *g_gore_cvar;
static uint32_t g_gore_comp, g_gore_damage;

static int e_gore_init(void *ai)
{
    int v = 0;
    if (!g_gore_init) return -1;
    __try {
        uint8_t *a = (uint8_t *)ai;
        const uint8_t *beh = *(const uint8_t * const *)(a + SH_AI_OFF_BEHAVIOR_DECL);
        uint8_t *gore = a + g_gore_comp;
        void *graph = *(void * const *)(gore + SH_AI_GORE_GRAPH);
        if (beh && *(const int32_t *)(beh + SH_AI_BEHAVIOR_MONSTER) == SH_AI_MONSTER_GENERIC && graph &&
            !*(void * const *)(gore + SH_AI_GORE_OWNER) && *g_gore_cvar != 0) {
            static int logged;
            g_gore_init(gore, ai, a + g_gore_damage, NULL, graph, NULL, NULL);
            v = 1;
            if (!logged++)
                backend_log("SCRIPTS: a demon of the generic monster type was given its gore component "
                            "(the game's spawn leaves it out)");
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_idle_turn_entry(void *ai, int turn)
{
    int v = -1;
    __try {
        const uint8_t *decl = *(const uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_BEHAVIOR_DECL);
        if (decl) {
            const uint8_t *list = *(const uint8_t * const *)(decl + SH_AI_BEHAVIOR_TURNPARMS);
            int count = *(const int *)(decl + SH_AI_BEHAVIOR_TURNCOUNT);
            v = (list && turn >= 0 && turn < count && *(const void * const *)(list + (size_t)turn * 8) != NULL) ? 1 : 0;
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_path(void *ai, const float goal[3], int key, float *len)
{
    struct { uint64_t global; uint64_t name; int key; int pad; } q;
    float reach[3] = { 0, 0, 0 }, length = 0;
    int st = -1;
    if (!g_path_query || !g_path_key || !g_path_global) return -1;
    __try {
        void *fsm = *(void **)((uint8_t *)ai + SH_AI_OFF_MOVE_FSM);
        const char *name = *(const char * const *)((uint8_t *)ai + SH_AI_OFF_PATH_NAME);
        const uint64_t *slot = (const uint64_t *)g_path_key(ai, 0, name);
        if (fsm && slot) {
            q.global = *g_path_global;
            q.name = *slot;
            q.key = key;
            q.pad = 0;
            st = g_path_query(fsm, &q, goal, 0.0f, reach, &length, 0);
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { st = -1; }
    if (st == 0 || st == 1) { *len = length; return 0; }
    if (st == 2) return 1;
    return st < 0 ? -1 : 2;
}

static uint32_t e_frame(void) { return sh_script_hooks_frame(); }

/* ---------------------------------------------------------------- park */

/* One slot per parked demon. The engine's FSM threads read it without a lock, so it never moves: it has one
 * slot per entity the game can hold, is read only below the high-water mark, and reuses a gone demon's slot. */
#define AI_PARKED_MAX SH_SCRIPT_ENGINE_ENTITIES
static sh_ai_park_slot g_parked[AI_PARKED_MAX];   /* sh_ai_park_drives, _release, _take */
static volatile LONG g_parked_used;   /* high-water mark of used slots */

/* The slot of `ai` while it is the same entity (its spawn id matches), -1
 * none. FSM worker threads and the game thread; reads only. */
static int parked_slot(void *ai)
{
    int i, used = (int)g_parked_used;
    if (!ai) return -1;
    for (i = 0; i < used; i++) {
        if (g_parked[i].ai == ai) {
            uint32_t id = spawn_id_of(ai);
            if (id != SH_SCRIPT_SPAWN_ID_NONE && id == (uint32_t)g_parked[i].spawn_id) return i;
        }
    }
    return -1;
}

/* A script drives the demon: parked and not released. */
static int script_drives(void *ai)
{
    int slot = parked_slot(ai);
    return slot >= 0 && sh_ai_park_drives(&g_parked[slot], spawn_id_of(ai));
}

/* What the engine's FSM is told about a parked demon this tick (sh_ai_park_holds), from the demon's own fields;
 * unreadable fields leave it parked. */
#define AI_HEALTH_CUR        (0x2B290u + 0x1Cu)  /* idAI2: idAIHealth +0x2B290, current +0x1C (script_api_common.c) */
#define AI_PAIN_JOINT_GROUP  0x8510u             /* idAI2: damageInfo.painJointGroupIndex, -1 when none (VK 0x140403DD0) */
static int parked_now(void *ai, LONG pain_until)
{
    float health = 1.0f;
    int group = -1, reaction = SH_COMBAT_PAIN_NONE;
    __try {
        health = *(const float *)((const uint8_t *)ai + AI_HEALTH_CUR);
        group = *(const int *)((const uint8_t *)ai + AI_PAIN_JOINT_GROUP);
        reaction = *(const int *)((const uint8_t *)ai + SH_COMBAT_AI_PAIN);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 1; }
    return sh_ai_park_holds(!(health <= 0.0f), group >= 0 || pain_until != 0, reaction);
}

/* IsRunningScript(ai): for a parked, unreleased demon whose spawn id still matches, what the park holds; else
 * the engine's answer. FSM worker threads; reads only. */
static uint64_t irs_detour(void *ai)
{
    int slot = parked_slot(ai);
    if (slot >= 0 && sh_ai_park_drives(&g_parked[slot], spawn_id_of(ai)))
        return (uint64_t)parked_now(ai, g_parked[slot].pain_until);
    return g_irs_orig(ai);
}

/* The move system's transition query (job threads). The engine's overshoot rule rejects a turn clip whose
 * root travels, so the request's own bit that lifts the rule is set for the turn of a demon a script drives;
 * every other move is left to the engine. */
typedef int (*ai_move_fn)(void *move, void *request, void *out, int kind);
static ai_move_fn g_move_target, g_move_orig;

static int move_detour(void *move, void *request, void *out, int kind)
{
    if (kind == SH_AI_MOVE_KIND_TURN && move && request) {
        __try {
            void *ai = *(void *const *)move;
            if (script_drives(ai)) *((uint8_t *)request + SH_AI_MOVE_REQ_OVERSHOOT) |= 1;
        } __except (EXCEPTION_EXECUTE_HANDLER) { }
    }
    return g_move_orig(move, request, out, kind);
}

/* Committed with the park hook. Without it a script's face() still turns a
 * demon whose turn clips stay in place. */
static void commit_move_detour(void)
{
    void *tramp;
    if (g_move_orig || !g_move_target) return;
    if (memcmp((const void *)g_move_target, k_ai_move_prologue, SH_AI_MOVE_STOLEN) != 0) { g_move_target = NULL; return; }
    tramp = hook_prepare((void *)g_move_target, (void *)move_detour, SH_AI_MOVE_STOLEN);
    if (!tramp) { g_move_target = NULL; return; }
    g_move_orig = (ai_move_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_move_orig = NULL;
        g_move_target = NULL;
        ai_log("Mod scripts: the turn hook could not be installed; a demon whose turn clips step is not turned by "
               "face() in this session.");
        return;
    }
    ai_log("SCRIPTS: turn hook installed at %p", (void *)g_move_target);
}

static int commit_detour(void)
{
    void *tramp;
    if (g_irs_orig && hook_is_installed((void *)g_irs_orig)) return 1;
    if (g_detour_failed || !g_irs_target) return 0;
    if (memcmp((const void *)g_irs_target, k_ai_irs_prologue, SH_AI_IRS_STOLEN) != 0) {
        g_detour_failed = 1;
        ai_log("Mod scripts cannot drive demons in this session: the game's script-state function is not the "
               "expected one (another tool may have changed it).");
        return 0;
    }
    tramp = hook_prepare((void *)g_irs_target, (void *)irs_detour, SH_AI_IRS_STOLEN);
    if (!tramp) {
        g_detour_failed = 1;
        ai_log("Mod scripts cannot drive demons in this session: the hook could not be prepared (%s).",
               hook_last_failure());
        return 0;
    }
    g_irs_orig = (ai_irs_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_irs_orig = NULL;
        g_detour_failed = 1;
        ai_log("Mod scripts cannot drive demons in this session: the hook could not be installed.");
        return 0;
    }
    ai_log("SCRIPTS: demon park hook installed at %p", (void *)g_irs_target);
    commit_move_detour();
    return 1;
}

/* ---- the engine's pain and death on a parked demon: requests to the alert cycle FSM, which refuses them while
 * a parked demon's cycle sits in ExecuteDoomscript. The request is detoured: on such a refusal the park opens
 * (IsRunningScript answers false), the cycle is asked to leave and the code is asked again inside the engine's
 * call. The park holds again once the reaction has played or after SH_AI_PAIN_TAKE_MS. */
typedef int      (*ai_pain_code_fn)(void *ai);
typedef uint8_t  (*ai_fsm_request_fn)(void *fsm, int code);
typedef void    *(*ai_fsm_get_fn)(void *owner);
static ai_fsm_request_fn g_fsm_request_target, g_fsm_request_orig;
static ai_pain_code_fn   g_pain_code;
static int               g_fsm_request_failed;
static int gm_clock(int *ms);
static int commit_hook(void *target, void *detour, const uint8_t *want, size_t stolen, void **orig, int *failed,
                       const char *what);

static void *alert_fsm_of(void *ai)
{
    void *owner = (uint8_t *)ai + SH_AI_FSM_OWNER, *fsm = NULL;
    __try {
        ai_fsm_get_fn get = (ai_fsm_get_fn)sh_ai_vfn(owner, SH_AI_FSM_GET_SLOT);
        if (get) fsm = get(owner);
    } __except (sh_ai_av_only(GetExceptionCode())) { fsm = NULL; }
    return fsm;
}

static int parked_slot_of_fsm(void *fsm)
{
    int i, used = (int)g_parked_used;
    for (i = 0; i < used; i++) {
        void *ai;
        if (g_parked[i].released) continue;
        ai = sh_ai_record_entity(g_parked[i].ai, (uint32_t)g_parked[i].spawn_id);
        if (ai && alert_fsm_of(ai) == fsm) return i;
    }
    return -1;
}

/* The alert cycle of a demon (-1 unreadable). */
static int alert_cycle_of(void *ai)
{
    int v = -1;
    __try { v = *(const int *)((const uint8_t *)ai + SH_AI_OFF_ALERT_CYCLE); }
    __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

/* An FSM's name and the state it is in now, "name/state", by the game's reflection: idFiniteStateMachine.name and
 * .curState -> idState.stateData -> idStateData.nameFromDecl (idAtomicStrings: the text's pointer). "?" for a part
 * that is unreadable. The offsets are looked up once. */
static volatile LONG g_fsm_rf;   /* 0 not looked up, 1 found, -1 missing */
static uint32_t g_fsm_o_name, g_fsm_o_cur, g_fsm_o_data, g_fsm_o_state;

static int fsm_rf_ready(void)
{
    const sh_rf_host *h;
    sh_rf_field f;
    if (g_fsm_rf) return g_fsm_rf > 0;
    h = sh_script_reflect_host();
    if (!h) return 0;
    if (!sh_rf_find_field(h, "idFiniteStateMachine", "name", &f) || f.size != 8) goto missing;
    g_fsm_o_name = f.offset;
    if (!sh_rf_find_field(h, "idFiniteStateMachine", "curState", &f)) goto missing;
    g_fsm_o_cur = f.offset;
    if (!sh_rf_find_field(h, "idState", "stateData", &f)) goto missing;
    g_fsm_o_data = f.offset;
    if (!sh_rf_find_field(h, "idStateData", "nameFromDecl", &f) || f.size != 8) goto missing;
    g_fsm_o_state = f.offset;
    InterlockedExchange(&g_fsm_rf, 1);
    return 1;
missing:
    InterlockedExchange(&g_fsm_rf, -1);
    return 0;
}

static size_t copy_text(const char *s, char *out, size_t at, size_t cap)
{
    if (!s) s = "?";
    while (at + 1 < cap && *s) out[at++] = *s++;
    out[at] = 0;
    return at;
}

static void fsm_state_name(void *fsm, char *out, size_t cap)
{
    size_t at = 0;
    if (!cap) return;
    strcpy_s(out, cap, "?");
    if (!fsm || !fsm_rf_ready()) return;
    __try {
        const uint8_t *f = (const uint8_t *)fsm;
        const uint8_t *st = *(const uint8_t *const *)(f + g_fsm_o_cur);
        const uint8_t *data = st ? *(const uint8_t *const *)(st + g_fsm_o_data) : NULL;
        at = copy_text(*(const char *const *)(f + g_fsm_o_name), out, 0, cap);
        at = copy_text("/", out, at, cap);
        copy_text(data ? *(const char *const *)(data + g_fsm_o_state) : NULL, out, at, cap);
    } __except (sh_ai_av_only(GetExceptionCode())) { strcpy_s(out, cap, "?"); }
}

/* The FSM that controls the demon now (aiVolatile.fsms.fsmManager.controllingFSM), NULL when unreadable. */
static void *controlling_fsm_of(void *ai)
{
    const sh_rf_host *h = sh_script_reflect_host();
    sh_rf_loc loc;
    char err[160];
    void *fsm = NULL;
    if (!h || !ai) return NULL;
    memset(&loc, 0, sizeof loc);
    if (!sh_rf_resolve(h, ai, "idAI2", "aiVolatile.fsms.fsmManager.controllingFSM", &loc, err, sizeof err)) return NULL;
    if (loc.kind == SH_RF_POINTER && loc.addr) {
        __try { fsm = *(void *const *)loc.addr; } __except (sh_ai_av_only(GetExceptionCode())) { fsm = NULL; }
    }
    sh_rf_loc_free(&loc);
    return fsm;
}

/* Logs a dying request on a parked demon (released or not): what became of it, where the alert cycle FSM stood
 * and what the park told the engine. */
static void dying_note(void *fsm, const char *how, uint8_t taken)
{
    int i, used = (int)g_parked_used;
    for (i = 0; i < used; i++) {
        uint32_t id = (uint32_t)g_parked[i].spawn_id;
        void *ai = sh_ai_record_entity(g_parked[i].ai, id);
        char state[96], ctl[96];
        int drives;
        if (!ai || alert_fsm_of(ai) != fsm) continue;
        fsm_state_name(fsm, state, sizeof state);
        fsm_state_name(controlling_fsm_of(ai), ctl, sizeof ctl);
        drives = sh_ai_park_drives(&g_parked[i], id);
        ai_log("SCRIPTS: dying request on a parked demon (slot %d, released %d): %s, taken %d, alert cycle %d, "
               "state %s, controlling %s, running script %d", i, (int)g_parked[i].released, how, (int)taken,
               alert_cycle_of(ai), state, ctl,
               drives ? (int)parked_now(ai, g_parked[i].pain_until) : (g_irs_orig ? (int)g_irs_orig(ai) : -1));
        return;
    }
}

/* Leave ExecuteDoomscript inside the caller's request. The way out to ac_default is a STATE link the FSM takes
 * only at its next update (neither the plain request nor the state-link request, VK 0x14064C900, takes it in a
 * call), by which time a dead demon's think reports "dead but not ALERTCYCLE_DYING". So the cycle is moved into
 * ac_default as the engine's entrance move does (SH_AI_SIG_FSM_MOVE): a move record with idTransitionCode and
 * code 5 through the FSM's vtable +0xA8 with the game time. Only a cycle in ExecuteDoomscript is moved. */
typedef void (*ai_game_time_fn)(void *game, int *out);
typedef void (*ai_fsm_take_fn)(void *fsm, void *move, int *time, uint8_t now, uint8_t forced);
static ai_game_time_fn g_game_time;
static const void     *g_fsm_code_vt;   /* idTransitionCode's vtable, from the entrance move's lea */

static int has_native_path(const uint8_t *alert)
{
    const sh_rf_host *host = sh_script_reflect_host();
    sh_rf_field manager, selector, linked;
    sh_ai_path_fields fields;
    if (!host ||
        !sh_rf_find_field(host, "idFiniteStateMachine", "manager", &manager) || manager.size != sizeof(void *) ||
        !sh_rf_find_field(host, "idStateData", "childFSMName", &selector) || selector.size != sizeof(void *) ||
        !sh_rf_find_field(host, "idState", "childFSM", &linked) || linked.size != sizeof(void *)) return 0;
    fields.data = g_fsm_o_data;
    fields.name = g_fsm_o_state;
    fields.manager = manager.offset;
    fields.selector = selector.offset;
    fields.linked = linked.offset;
    return sh_ai_fsm_has_native_path(alert, &fields);
}

/* The stock path state returns to ac_default or yields to a native interaction, pain or death. */
static int e_body_status(void *ai, enum sh_ai_body_query query)
{
    const uint8_t *fsm;
    int busy = -1;
    if (query == SH_AI_BODY_REACTING) {
        /* Death precedes the alert-cycle transition. Only the two additive
         * twitch reactions (1 and 2) leave the combat animation in control. */
        __try {
            float hp = *(const float *)((const uint8_t *)ai + AI_HEALTH_CUR);
            int pain = *(const int *)((const uint8_t *)ai + SH_COMBAT_AI_PAIN);
            return hp <= 0.0f || pain > 2;
        } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    }
    fsm = (const uint8_t *)alert_fsm_of(ai);
    if (!fsm || !fsm_rf_ready()) return -1;
    __try {
        const char *state = sh_ai_state_name_of(*(const uint8_t *const *)(fsm + g_fsm_o_cur), g_fsm_o_data, g_fsm_o_state);
        if (state && query == SH_AI_BODY_SCRIPT_READY) busy = !strcmp(state, "ExecuteDoomscript");
        else if (state && (query != SH_AI_BODY_PATH || has_native_path(fsm)))
            busy = strcmp(state, "ac_default") && strcmp(state, "behaviors") && strcmp(state, "ExecuteDoomscript");
    } __except (sh_ai_av_only(GetExceptionCode())) { busy = -1; }
    return busy;
}

/* 1 the alert cycle was moved into ac_default; 0 it was not in ExecuteDoomscript (nothing done); -1 a call, the
 * reflection or ac_default is missing; -2 a fault. *time_ms: the game time the move was given. */
static int fsm_enter_default(void *fsm, int *time_ms)
{
    void *gm = sh_entity_gamemgr();
    int t[4] = { 0, 0, 0, 0 }, n = 0, i, at;
    const char *names[FSM_STATES_MAX];
    const uint8_t *const *states = NULL;
    unsigned char move[SH_AI_FSM_MOVE_SIZE];
    ai_fsm_take_fn take;
    *time_ms = -1;
    if (!fsm || !gm || !g_game_time || !g_fsm_code_vt || !fsm_rf_ready()) return -1;
    __try {
        const uint8_t *f = (const uint8_t *)fsm;
        const char *cur = sh_ai_state_name_of(*(const uint8_t *const *)(f + g_fsm_o_cur), g_fsm_o_data, g_fsm_o_state);
        if (!cur || strcmp(cur, "ExecuteDoomscript")) return 0;
        states = *(const uint8_t *const *const *)(f + SH_AI_FSM_STATES);
        n = *(const int *)(f + SH_AI_FSM_STATE_COUNT);
        if (!states || n <= 0) return -1;
        if (n > FSM_STATES_MAX) n = FSM_STATES_MAX;
        for (i = 0; i < n; i++) names[i] = sh_ai_state_name_of(states[i], g_fsm_o_data, g_fsm_o_state);
        at = sh_ai_fsm_state_find(names, n, "ac_default");
        if (at < 0) return -1;
        take = (ai_fsm_take_fn)sh_ai_vfn(fsm, SH_AI_FSM_TAKE_SLOT);
        if (!take) return -1;
        sh_ai_fsm_move_init(move, g_fsm_code_vt, states[at]);
        g_game_time(gm, t);
        *time_ms = t[0];
        take(fsm, move, t, 1, 1);
    } __except (sh_ai_av_only(GetExceptionCode())) { return -2; }
    return 1;
}

static void dying_leave_note(void *fsm, int moved, int time_ms)
{
    char state[96];
    fsm_state_name(fsm, state, sizeof state);
    ai_log("SCRIPTS: dying request: the move into ac_default answered %d at game time %d (entrance move %s, game time "
           "%s); state now %s", moved, time_ms, g_fsm_code_vt ? "found" : "missing", g_game_time ? "found" : "missing",
           state);
}

static uint8_t fsm_request_detour(void *fsm, int code)
{
    uint8_t taken = g_fsm_request_orig(fsm, code);
    int slot, now = 0;
    if (code == SH_AI_CODE_DYING && fsm && !taken) dying_note(fsm, "first ask", taken);
    if (taken || !fsm || !sh_ai_fsm_code_yields(code)) return taken;
    slot = parked_slot_of_fsm(fsm);
    if (slot < 0 || InterlockedCompareExchange(&g_parked[slot].fsm_busy, 1, 0) != 0) {
        if (code == SH_AI_CODE_DYING) dying_note(fsm, slot < 0 ? "not parked now" : "busy", taken);
        return taken;
    }
    if (gm_clock(&now)) {
        int moved = -1, t = -1;
        InterlockedExchange(&g_parked[slot].pain_until, (LONG)(now + SH_AI_PAIN_TAKE_MS));
        __try {
            moved = fsm_enter_default(fsm, &t);
            if (code == SH_AI_CODE_DYING) dying_leave_note(fsm, moved, t);
            taken = g_fsm_request_orig(fsm, code);
        } __except (sh_ai_av_only(GetExceptionCode())) { taken = 0; }
        if (code == SH_AI_CODE_DYING) dying_note(fsm, "after the move into ac_default", taken);
    } else if (code == SH_AI_CODE_DYING) {
        dying_note(fsm, "no game clock, so not asked again", taken);
    }
    InterlockedExchange(&g_parked[slot].fsm_busy, 0);
    return taken;
}

/* Every frame (the game thread): the park opened for a refused request holds again when the reaction plays, the
 * demon is dead or the time is up; until then a still-refused pain is asked for again. */
static void pain_take_step(void)
{
    int i, used = (int)g_parked_used, now = 0;
    if (!g_fsm_request_orig || !gm_clock(&now)) return;
    for (i = 0; i < used; i++) {
        void *ai;
        LONG until = g_parked[i].pain_until;
        float health = 0.0f;
        int playing = SH_COMBAT_PAIN_NONE, done = 1;
        if (!until) continue;
        ai = sh_ai_record_entity(g_parked[i].ai, (uint32_t)g_parked[i].spawn_id);
        if (ai) {
            __try {
                health = *(const float *)((const uint8_t *)ai + AI_HEALTH_CUR);
                playing = *(const int *)((const uint8_t *)ai + SH_COMBAT_AI_PAIN);
                if (sh_ai_pain_take_next(!(health <= 0.0f), playing, now, (int)until)) {
                    void *fsm = alert_fsm_of(ai);
                    int code = g_pain_code ? g_pain_code(ai) : 0;
                    done = fsm && code && g_fsm_request_target(fsm, code);
                }
            } __except (sh_ai_av_only(GetExceptionCode())) { done = 1; }
        }
        if (done) InterlockedExchange(&g_parked[i].pain_until, 0);
    }
}

static void pain_take_commit(void)
{
    if (!g_fsm_request_target) return;
    (void)commit_hook((void *)g_fsm_request_target, (void *)fsm_request_detour, k_ai_fsm_request_prologue,
                      SH_AI_FSM_REQUEST_STOLEN, (void **)&g_fsm_request_orig, &g_fsm_request_failed,
                      "a scripted demon's pain and death");
}

/* ---- a pain a script asks for (ai:request_pain): repeats the engine's pain start (SH_AI_SIG_PAIN_START) with
 * its own calls (script_api_ai.h, SH_AI_PS_*): the gates, CheckPainAnim's clip choice, the request at ai +0x8678
 * and the alert cycle's transition (232 pain, 233 light, 237/238 stagger). The enterPainState event (1450; VK
 * 0x1414A1FAA) only writes the pain field with no state to end it, so it is not used. */
typedef int      (*ps_intensity_fn)(void *ai, void *damage_info, float damage);
typedef int      (*ps_dir_fn)(void *dirs, const float *dir, int n);
typedef void    *(*ps_group_fn)(void *ai, int *out, uint16_t joint);
typedef int (*ps_group_index_fn)(const void *groups, int kind, uint16_t joint);
static ps_group_index_fn g_pain_group_index;
typedef uint64_t (*ps_check_fn)(void *ai, void *damage_info, uint16_t *joint, int intensity, const float *dir,
                                void *row, int *dir_index, int *reaction, const char **str_a, const char **str_b,
                                int *index, uint8_t *flag_a, uint8_t *flag_b, uint8_t *flag_c);
typedef void    *(*ps_str_fn)(void *str, const char *text);
typedef void     (*ps_handle_fn)(void *handle, void *entity);
typedef void    *(*ps_copy_fn)(void *dst, const void *src);
typedef void     (*ps_dtor_fn)(void *damage_info);
typedef void    *(*ps_busy_fn)(void *p);
typedef void     (*ps_bb_set_fn)(void *bb, const void *key, int value);
typedef void     (*ps_bb_clear_fn)(void *bb, const void *key);
static struct {
    ps_intensity_fn intensity;
    ps_dir_fn       dir_index;
    ps_group_fn     group;
    ps_check_fn     check;
    ps_str_fn       str_assign;
    ps_handle_fn    handle_set;
    ps_copy_fn      damage_copy;
    ps_dtor_fn      damage_dtor;
    ps_copy_fn      assign;
    ps_busy_fn      busy;
    ps_bb_set_fn    bb_set;
    ps_bb_clear_fn  bb_clear;
    const void     *key;
    const char     *empty;
} g_ps;

static int e_clear_enemy(void *ai)
{
    if (!g_ps.handle_set) return 0;
    __try { sh_ai_commit_target(ai, NULL, SH_SCRIPT_SPAWN_ID_NONE, g_ps.handle_set); }
    __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static int e_replace_action_entity(void *ai, void *expected, void *next)
{
    void *slot = (uint8_t *)ai + SH_AI_OFF_ACTION_ENTITY;
    if (!g_ptr_get || !g_ps.handle_set) return -1;
    __try {
        if (g_ptr_get(slot) != expected) return 0;
        if (expected != next) g_ps.handle_set(slot, next);
        return 1;
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
}

static void ps_resolve(const uint8_t *s)
{
#define PS_CALL(off) ((const void *)(s + (off) + 5 + rel32_at(s + (off) + 1)))
#define PS_LEA(off)  ((const void *)(s + (off) + 7 + rel32_at(s + (off) + 3)))
    static const uint32_t calls[] = {
        SH_AI_PS_INTENSITY_CALL, SH_AI_PS_DIR_CALL, SH_AI_PS_GROUP_CALL, SH_AI_PS_CHECK_CALL, SH_AI_PS_STR_CALL,
        SH_AI_PS_HANDLE_CALL, SH_AI_PS_DAMAGE_COPY_CALL, SH_AI_PS_ASSIGN_CALL, SH_AI_PS_BUSY_CALL,
        SH_AI_PS_BB_SET_CALL, SH_AI_PS_BB_CLEAR_CALL, SH_AI_PS_DAMAGE_DTOR_CALL
    };
    size_t i;
    memset(&g_ps, 0, sizeof g_ps);
    for (i = 0; i < sizeof calls / sizeof calls[0]; i++) if (s[calls[i]] != 0xE8) return;
    if (memcmp(s + SH_AI_PS_KEY_LEA, "\x48\x8D\x15", 3) || memcmp(s + SH_AI_PS_EMPTY_LEA, "\x48\x8D\x15", 3)) return;
    g_ps.intensity = (ps_intensity_fn)PS_CALL(SH_AI_PS_INTENSITY_CALL);
    g_ps.dir_index = (ps_dir_fn)PS_CALL(SH_AI_PS_DIR_CALL);
    g_ps.group = (ps_group_fn)PS_CALL(SH_AI_PS_GROUP_CALL);
    g_ps.check = (ps_check_fn)PS_CALL(SH_AI_PS_CHECK_CALL);
    g_ps.str_assign = (ps_str_fn)PS_CALL(SH_AI_PS_STR_CALL);
    g_ps.handle_set = (ps_handle_fn)PS_CALL(SH_AI_PS_HANDLE_CALL);
    g_ps.damage_copy = (ps_copy_fn)PS_CALL(SH_AI_PS_DAMAGE_COPY_CALL);
    g_ps.assign = (ps_copy_fn)PS_CALL(SH_AI_PS_ASSIGN_CALL);
    g_ps.busy = (ps_busy_fn)PS_CALL(SH_AI_PS_BUSY_CALL);
    g_ps.bb_set = (ps_bb_set_fn)PS_CALL(SH_AI_PS_BB_SET_CALL);
    g_ps.bb_clear = (ps_bb_clear_fn)PS_CALL(SH_AI_PS_BB_CLEAR_CALL);
    g_ps.damage_dtor = (ps_dtor_fn)PS_CALL(SH_AI_PS_DAMAGE_DTOR_CALL);
    g_ps.key = PS_LEA(SH_AI_PS_KEY_LEA);
    g_ps.empty = (const char *)PS_LEA(SH_AI_PS_EMPTY_LEA);
#undef PS_CALL
#undef PS_LEA
}

static int ps_why(char *why, size_t cap, const char *text)
{
    if (why && cap) _snprintf_s(why, cap, _TRUNCATE, "%s", text);
    return 0;
}

/* The pain start's gates that need no hit, in its order. NULL passes. */
static const char *ps_gate(void *ai, int reaction)
{
    const uint8_t *a = (const uint8_t *)ai;
    const uint8_t *bdef, *fsm_anim, *table;
    int injured, now = 0;
    const char *why = NULL;
    uint8_t (*dead)(void *);
    if (a[SH_AI_PS_OFF_REMOTE]) return "this machine does not start the demon's pain";
    if (a[SH_AI_PS_OFF_FORCED_A] && a[SH_AI_PS_OFF_FORCED_B]) return "the demon's pain is forced elsewhere";
    if (*(const int *)(a + SH_AI_PS_OFF_DISABLED)) return "the demon's pain is disabled";
    if (!sh_ai_request_pain_admits(reaction, *(const int *)(a + SH_COMBAT_AI_PAIN), &why)) return why;
    if (gm_clock(&now) && sh_ai_blocked(ai, spawn_id_of(ai), reaction, now)) return "the reaction is blocked (block_pain)";
    bdef = *(const uint8_t *const *)(a + SH_AI_PS_OFF_BEHAVIOR);
    if (!bdef || !(bdef[0xD4] & 1)) return "the demon cannot take damage";
    if (bdef[0xD6] & 4) return "the demon's injured state disables pain";
    dead = (uint8_t (*)(void *))sh_ai_vfn(ai, SH_AI_PS_VSLOT_DEAD);
    if (!dead || dead(ai)) return "the demon is dead";
    fsm_anim = *(const uint8_t *const *)(a + SH_AI_PS_OFF_ANIMFSM);
    if (!fsm_anim || fsm_anim[0x199C]) return "the demon plays a traversal";
    injured = *(const int *)(a + SH_AI_PS_OFF_INJURED);
    table = *(const uint8_t *const *)(a + SH_AI_PS_OFF_INJURED_TABLE);
    if (injured >= 1 && (!table || !(table[0x44 + (size_t)injured * 0x48] & 2))) return "the demon's injured state takes no pain";
    if (!a[SH_AI_PS_OFF_CAN_PAIN]) return "the demon takes no pain";
    return NULL;
}

static int e_request_pain(void *ai, int reaction, float damage, int location, char *why, size_t cap)
{
    __declspec(align(16)) uint8_t req[0x6A0];
    __declspec(align(16)) uint8_t row[0x40];
    uint8_t *a = (uint8_t *)ai, *bb;
    const char *refused = NULL, *str_a, *str_b;
    void *fsm, *enemy, *damage_info;
    float dir[3] = { 0.0f, 0.0f, 0.0f }, me[3], them[3], len;
    uint16_t joint = 0xFFFF;
    int intensity = 1, dir_index = 0, group = 0, index = 0, asked = reaction, code = 0, flags;
    uint8_t flag_a = 1, flag_b = 0, flag_c = 0, taken = 0;
    if (!g_ps.check || !g_pain_code || !g_fsm_request_target) return -1;
    if (location >= 0) {
        const sh_script_engine *engine = sh_script_api_engine();
        float pose[12];
        int frame;
        if (!engine || !engine->joint_snapshot ||
            !engine->joint_snapshot(ai, &location, 1, pose, &frame))
            return ps_why(why, cap, "the joint is not in the demon's published pose");
        joint = (uint16_t)location;
    }
    if (reaction <= SH_COMBAT_PAIN_NONE || reaction >= SH_AI_PAIN_REACTIONS) return ps_why(why, cap, "it is not a pain reaction");
    __try {
        refused = ps_gate(ai, reaction);
        if (refused) return ps_why(why, cap, refused);
        fsm = alert_fsm_of(ai);
        if (!fsm) return ps_why(why, cap, "the demon has no alert cycle");
        /* the hit: from the enemy toward the demon, or from the front (the engine's own scripted pushback) */
        enemy = e_enemy(ai);
        if (enemy && e_origin(ai, me) && e_origin(enemy, them)) {
            dir[0] = me[0] - them[0]; dir[1] = me[1] - them[1]; dir[2] = me[2] - them[2];
        }
        len = (float)sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (len > 1e-3f) { dir[0] /= len; dir[1] /= len; dir[2] /= len; }
        else {
            float yaw = 0.0f;
            if (!e_yaw(ai, &yaw)) return ps_why(why, cap, "the demon's facing is unreadable");
            dir[0] = -(float)cos(yaw * AI_PI / 180.0); dir[1] = -(float)sin(yaw * AI_PI / 180.0); dir[2] = 0.0f;
        }
        damage_info = a + SH_AI_PS_OFF_REQUEST + SH_AI_PS_REQ_DAMAGE;
        intensity = g_ps.intensity(ai, damage_info, damage);
        dir_index = g_ps.dir_index(a + SH_AI_PS_OFF_DIRS, dir, 4);
        g_ps.group(ai, &group, joint);
        memset(row, 0, sizeof row);
        str_a = str_b = g_ps.empty;
        {
            /* The damage pass supplies the pain group (kind 1) separately
             * from the damage group (kind 0). CheckPainAnim otherwise uses
             * the damage name, which need not be a location in the web. */
            int *pending = (int *)(a + AI_PAIN_JOINT_GROUP);
            int saved = *pending, selected = -1;
            uint8_t found;
            if (location >= 0) {
                const uint8_t *animator = *(const uint8_t *const *)(a + 0x3DB0);
                const uint8_t *model = animator ? *(const uint8_t *const *)(animator + 0xE90) : NULL;
                if (!model || !g_pain_group_index) return -1;
                selected = g_pain_group_index(model + 0xC0, 1, joint);
                if (selected < 0) return ps_why(why, cap, "the joint has no pain group");
            }
            __try {
                if (selected >= 0) *pending = selected;
                found = (uint8_t)g_ps.check(ai, damage_info, &joint, intensity, dir, row, &dir_index, &asked,
                                            &str_a, &str_b, &index, &flag_a, &flag_b, &flag_c);
            } __finally {
                if (selected >= 0) *pending = saved;
            }
            if (!found) return ps_why(why, cap, "the pain graph has no clip for it");
        }
        {
            const char **left = (const char **)(a + SH_AI_PS_OFF_PAIN_STRINGS);
            if (left[0] && left[0][0]) { str_b = left[0]; g_ps.str_assign(&left[0], g_ps.empty); }
            if (left[1] && left[1][0]) { str_a = left[1]; g_ps.str_assign(&left[1], g_ps.empty); }
        }
        memset(req, 0, sizeof req);
        memcpy(req + 0x00, &asked, 4);
        memcpy(req + 0x08, &str_a, 8);
        memcpy(req + 0x10, &str_b, 8);
        memcpy(req + 0x18, &index, 4);
        flags = (flag_a ? 1 : 0) | (flag_b ? 2 : 0) | (flag_c ? 4 : 0);
        memcpy(req + 0x1C, &flags, 4);
        memcpy(req + 0x20, &joint, 2);
        {
            static const int32_t none_id = 0x1FFFFFE;
            static const int64_t none_spawn = -1;
            memcpy(req + 0x28, &none_id, 4); memcpy(req + 0x2C, &none_spawn, 8);
            memcpy(req + 0x40, &none_id, 4); memcpy(req + 0x44, &none_spawn, 8);
            g_ps.handle_set(req + 0x28, enemy);
            g_ps.handle_set(req + 0x40, enemy);
        }
        memcpy(req + 0x58, &group, 4);
        memcpy(req + 0x5C, &dir_index, 4);
        memcpy(req + 0x60, &intensity, 4);
        g_ps.damage_copy(req + SH_AI_PS_REQ_DAMAGE, damage_info);
        memcpy(req + SH_AI_PS_REQ_DIR, dir, 12);
        g_ps.assign(a + SH_AI_PS_OFF_REQUEST, req);
        if (g_ps.busy(*(void **)((uint8_t *)fsm + 0x60))) refused = "the alert cycle is moving";
        else {
            bb = a + SH_AI_PS_OFF_BLACKBOARD;
            if (!(*(const uint8_t *const *)(a + SH_AI_PS_OFF_BB_FLAG))[0xD8]) g_ps.bb_clear(bb, g_ps.key);
            else g_ps.bb_set(bb, g_ps.key, 1);
            code = g_pain_code(ai);
            taken = code ? g_fsm_request_target(fsm, code) : 0;
            g_ps.bb_clear(bb, g_ps.key);
            if (!taken) refused = code ? "the alert cycle refused it" : "the alert cycle takes no pain now";
        }
        g_ps.damage_dtor(req + SH_AI_PS_REQ_DAMAGE);
    } __except (sh_ai_av_only(GetExceptionCode())) {
        return ps_why(why, cap, "the demon's memory was unreadable");
    }
    if (refused) return ps_why(why, cap, refused);
    return 1;
}

static int mark_scripted_combat(void *ai);

static int e_park(void *ai, int scripted_combat)
{
    uint32_t id = spawn_id_of(ai);
    int free_slot, used = (int)g_parked_used;
    if (id == SH_SCRIPT_SPAWN_ID_NONE || !commit_detour()) return 0;
    if (scripted_combat && !mark_scripted_combat(ai)) return 0;
    free_slot = sh_ai_park_slot_for(g_parked, used, AI_PARKED_MAX, ai, id);
    if (free_slot < 0) return 0;   /* every entity the game can hold is a parked demon */
    if (g_parked[free_slot].ai == ai && (uint32_t)g_parked[free_slot].spawn_id == id) {
        sh_ai_park_take(&g_parked[free_slot]);
        return 1;
    }
    g_parked[free_slot].ai = NULL;
    InterlockedExchange(&g_parked[free_slot].pain_until, 0);
    InterlockedExchange(&g_parked[free_slot].released, 0);
    InterlockedExchange(&g_parked[free_slot].spawn_id, (LONG)id);
    InterlockedExchangePointer((PVOID volatile *)&g_parked[free_slot].ai, ai);
    if (free_slot >= used) InterlockedExchange(&g_parked_used, free_slot + 1);
    pain_take_commit();
    return 1;
}

static const char *atom_of(const char *text);

/* Direct inline actors can bind the same script without inheriting its declared idle/search marker. */
static int mark_scripted_combat(void *ai)
{
    const char *atom = atom_of(SH_SCRIPTED_COMBAT_KEY);
    uint8_t *memory = (uint8_t *)ai + SH_AI_OFF_TEMP_MEMORY;
    __try {
        return sh_ai_ensure_scripted_combat(memory, atom, g_ps.bb_set);
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
}

/* ai:release(): the slot stays the demon's (the next park finds it) and is
 * marked released; a pain the park had opened for is the engine's now. */
static int e_release(void *ai, int scripted_combat)
{
    int slot;
    if (scripted_combat && !mark_scripted_combat(ai)) return -1;
    slot = parked_slot(ai);
    if (slot >= 0) sh_ai_park_release(&g_parked[slot]);
    return 1;
}

/* The anim web's set-variable-by-name (SH_AI_SIG_WEB_SCALAR_SET). */
typedef uint8_t (*ai_web_scalar_set_fn)(void *animator, const char *const *atom, float value);
static ai_web_scalar_set_fn g_web_scalar_set;

static int e_anim_variable(void *ai, const char *name, float value)
{
    const char *atom = atom_of(name);
    uint8_t found = 0;
    if (!g_web_scalar_set || !atom) return -1;
    __try {
        found = g_web_scalar_set((uint8_t *)ai + SH_AI_OFF_WEB_ANIMATOR, &atom, value);
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    return found ? 1 : 0;
}

/* ------------------------------------------ the brain's calls: engine side */

typedef void *(*ai_anim_of_prop_fn)(void *prop, void *model, int variant);
typedef void  (*ai_anim_delta_fn)(void *anim, float *delta, float *axis);
typedef void *(*ai_fire_decl_fn)(void *weapon, int mode);
typedef void  (*ai_focus_fn)(void *ai, int focus, const float *pos, uint8_t keep, int ms, int reason);
typedef void  (*ai_intern_fn)(const char **slot, const char *text);
typedef uint64_t (*ai_threat_row_fn)(void *threat, void *actor, const uint8_t *row, int64_t state, uint64_t a5,
                                     uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11);
typedef float (*ai_path_length_fn)(void *move_fsm, const uint8_t *path);
typedef int  *(*ai_clock_fn)(void *gm, int *out, int group);

static ai_anim_of_prop_fn g_anim_of_prop;
static ai_anim_delta_fn   g_anim_delta;
static ai_fire_decl_fn    g_fire_decl;
static const int32_t     *g_slot_table;
static ai_focus_fn        g_focus;
static ai_intern_fn       g_intern;
static uint8_t           *g_recoil_site;      /* checked again before each write */
static uint8_t           *g_pain_site;        /* the 14 bytes the stub replaces */
static ai_threat_row_fn   g_threat_target, g_threat_orig;
static ai_path_length_fn  g_plen_target, g_plen_orig;
static void              *g_pain_tramp;
static uint8_t           *g_pain_stub;
static int                g_threat_failed, g_plen_failed, g_pain_failed;

#define AI_NODE_LIST        0x58u    /* animWeb decl: node pointers, count +0x60 */
#define AI_NODE_COUNT       0x60u
#define AI_NODE_SUBWEB      0x02u    /* node: short subweb index, short state-name index */
#define AI_NODE_STATE       0x04u
#define AI_NODE_MODELS      0x38u    /* node: model rows (stride 0x40, short key +0), count +0x40 */
#define AI_NODE_MODEL_COUNT 0x40u
#define AI_MODEL_ROW        0x40u
#define AI_MODEL_PROPS      0x18u    /* model row: animation props (stride 0x18), count +0x20 */
#define AI_MODEL_PROP_COUNT 0x20u
#define AI_PROP_STRIDE      0x18u
#define AI_WEB_MODELS       0xA0u    /* animWeb decl: model list (+8 of its first row), count +0xA8 */
#define AI_WEB_MODEL_COUNT  0xA8u
#define AI_WEB_SUBWEBS      0x70u
#define AI_WEB_SUBWEB_COUNT 0x78u
#define AI_WEB_STATES       0x88u
#define AI_WEB_STATE_COUNT  0x90u
#define AI_ANIM_FRAMES      0x58u    /* idMD6Anim: the frame data the delta reads (NULL: none) */
#define AI_HOLDER_SLOT_BASE 4        /* holder + (slot + 4) * 0x10: the next-pull time */

/* The game clock the weapon holder and the threat table read: idGameLocal vtable +0x810 (game, out, group 1)
 * gives int milliseconds. Any thread; 1 when read. */
#define AI_GAME_CLOCK_SLOT 0x810u
static int gm_clock(int *ms)
{
    void *gm = sh_entity_gamemgr();
    ai_clock_fn f = (ai_clock_fn)sh_ai_vfn(gm, AI_GAME_CLOCK_SLOT);
    int buf[4] = { 0, 0, 0, 0 }, ok = 0;
    if (!gm || !f) return 0;
    __try {
        const int *t = f(gm, buf, 1);
        if (t) { *ms = *t; ok = 1; }
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_eye(void *ai, float out[3])
{
    sh_script_earg r;
    float o[3];
    if (!e_origin(ai, o) || !sh_script_api_event(ai, "getMaxs", NULL, 0, &r) || r.type != 'v' || r.v[2] <= 0) return 0;
    out[0] = o[0]; out[1] = o[1]; out[2] = o[2] + r.v[2] * 0.9f;   /* nine tenths of the demon's height */
    return 1;
}

static int e_sight(void *ai, const float from[3], const float to[3], void *target)
{
    const sh_script_engine *c = sh_script_api_engine();
    sh_script_trace t;
    if (!c || !c->trace || !c->trace(from, to, spawn_id_of(ai), &t)) return -1;
    if (!(t.fraction < 1.0f)) return 1;
    return target && t.hit_spawn_id != SH_SCRIPT_SPAWN_ID_NONE && t.hit_spawn_id == spawn_id_of(target);
}

static int e_ground(const float pos[3], float out[3])
{
    const sh_script_engine *c = sh_script_api_engine();
    return c && c->ground && c->ground(pos, out);
}

/* The engine's world trace from `from` to `to`, passing through up to AI_WORLD_HOPS players and demons
 * (the first trace passes `ai`): 1 with the world's hit in *t, 0 nothing hit, -1 unreadable. */
#define AI_WORLD_HOPS 6
static int world_trace(void *ai, const float from[3], const float to[3], sh_script_trace *t)
{
    const sh_script_engine *c = sh_script_api_engine();
    float at[3], dir[3], len;
    uint32_t ignore = spawn_id_of(ai);
    int hop, i;
    if (!c || !c->trace) return -1;
    memcpy(at, from, sizeof at);
    for (i = 0; i < 3; i++) dir[i] = to[i] - from[i];
    len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(len > 1e-3f)) return 0;
    for (i = 0; i < 3; i++) dir[i] /= len;
    for (hop = 0; hop < AI_WORLD_HOPS; hop++) {
        void *hit;
        int kind;
        if (!c->trace(at, to, ignore, t)) return -1;
        if (!(t->fraction < 1.0f)) return 0;
        if (t->hit_spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return 1;
        hit = c->resolve ? c->resolve(t->hit_spawn_id) : NULL;
        kind = hit && c->kind ? c->kind(hit) : SH_SCRIPT_KIND_OTHER;
        if (kind != SH_SCRIPT_KIND_AI && kind != SH_SCRIPT_KIND_PLAYER) return 1;
        ignore = t->hit_spawn_id;                                 /* go on past it */
        for (i = 0; i < 3; i++) at[i] = t->end[i] + dir[i] * 2.0f;
    }
    return 1;
}

static int e_world_clear(void *ai, const float from[3], const float to[3])
{
    sh_script_trace t;
    int st = world_trace(ai, from, to, &t);
    return st < 0 ? -1 : st == 0;
}

static int e_world_ground(void *ai, const float pos[3], float out[3])
{
    sh_script_trace t;
    float from[3], to[3];
    from[0] = to[0] = pos[0];
    from[1] = to[1] = pos[1];
    from[2] = pos[2] + SH_SCRIPT_GROUND_ABOVE;
    to[2] = pos[2] - SH_SCRIPT_GROUND_DEPTH;
    if (world_trace(ai, from, to, &t) != 1 || t.normal[2] < SH_SCRIPT_GROUND_FLAT) return 0;
    memcpy(out, t.end, 3 * sizeof(float));
    return 1;
}

static int read_name(const char *src, char *out, size_t cap)
{
    size_t i = 0;
    out[0] = 0;
    if (!src) return 0;
    for (; i + 1 < cap && src[i]; i++) out[i] = src[i];
    out[i] = 0;
    return 1;
}

/* The node of the demon's animWeb named "subweb/state" (or "state"). */
static const uint8_t *web_node(const uint8_t *web, const char *name)
{
    const uint8_t *const *nodes = *(const uint8_t *const *const *)(web + AI_NODE_LIST);
    int n = *(const int *)(web + AI_NODE_COUNT), i;
    const uint8_t *subwebs = *(const uint8_t *const *)(web + AI_WEB_SUBWEBS);
    const char *const *states = *(const char *const *const *)(web + AI_WEB_STATES);
    int nsub = *(const int *)(web + AI_WEB_SUBWEB_COUNT), nstate = *(const int *)(web + AI_WEB_STATE_COUNT);
    const char *slash = strrchr(name, '/');
    if (!nodes || n <= 0 || n > 100000) return NULL;
    for (i = 0; i < n; i++) {
        const uint8_t *node = nodes[i];
        char sub[96], state[96];
        short si, ti;
        if (!node) continue;
        si = *(const short *)(node + AI_NODE_SUBWEB);
        ti = *(const short *)(node + AI_NODE_STATE);
        if (ti < 0 || ti >= nstate || !read_name(states[ti], state, sizeof state)) continue;
        if (_stricmp(state, slash ? slash + 1 : name)) continue;
        if (!slash) return node;
        sub[0] = 0;
        if (si >= 0 && si < nsub)
            read_name(*(const char *const *)(subwebs + (size_t)si * 0x38u + 0x18u), sub, sizeof sub);
        if (strlen(sub) == (size_t)(slash - name) && !_strnicmp(sub, name, (size_t)(slash - name))) return node;
    }
    return NULL;
}

static int e_anim_delta(void *ai, const char *name, int index, float out[3], int *count)
{
    int st = -1;
    if (count) *count = 0;
    if (!g_anim_of_prop || !g_anim_delta) return -1;
    __try {
        const uint8_t *web = *(const uint8_t *const *)((const uint8_t *)ai + SH_AI_OFF_ANIMWEB);
        const uint8_t *node = web ? web_node(web, name) : NULL, *row = NULL;
        void *model = NULL;
        int k, nrows;
        if (!node) return -1;
        st = 0;
        if (*(const int *)(web + AI_WEB_MODEL_COUNT) > 0)
            model = *(void *const *)(*(const uint8_t *const *)(web + AI_WEB_MODELS) + 8);
        nrows = *(const int *)(node + AI_NODE_MODEL_COUNT);
        for (k = 0; k < nrows && k < 64; k++) {
            const uint8_t *r = *(const uint8_t *const *)(node + AI_NODE_MODELS) + (size_t)k * AI_MODEL_ROW;
            if (*(const short *)r == 0) { row = r; break; }
        }
        if (row) {
            int nprops = *(const int *)(row + AI_MODEL_PROP_COUNT);
            if (count) *count = nprops;
            if (index >= 0 && index < nprops) {
                uint8_t *prop = *(uint8_t *const *)(row + AI_MODEL_PROPS) + (size_t)index * AI_PROP_STRIDE;
                uint8_t *anim = (uint8_t *)g_anim_of_prop(prop, model, 0);
                if (anim && *(void *const *)(anim + AI_ANIM_FRAMES)) {
                    g_anim_delta(anim, out, NULL);
                    st = out[0] == out[0] && out[1] == out[1] && out[2] == out[2];
                }
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { st = -1; }
    return st;
}

static int e_weapon_use(void *ai, const char *name)
{
    int st = 0;
    __try {
        const uint8_t *decl = *(const uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_BEHAVIOR_DECL);
        const uint8_t *list = decl ? *(const uint8_t * const *)(decl + SH_AI_BEHAVIOR_WEAPON_USES) : NULL;
        int n = decl ? *(const int32_t *)(decl + SH_AI_BEHAVIOR_WEAPON_USES + 8) : 0, i;
        if (!list || n <= 0 || n > SH_AI_WEAPON_USE_MAX) return decl ? 0 : -1;
        for (i = 0; i < n; i++) {
            const char *entry = *(const char * const *)(list + (size_t)i * SH_AI_WEAPON_USE_ENTRY);
            if (entry && !strcmp(entry, name)) {
                *(int32_t *)((uint8_t *)ai + SH_AI_OFF_WEAPON_USE_INDEX) = i;
                st = 1;
                break;
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { st = -1; }
    return st;
}

static int e_set_recoil(void *ai, float alpha)
{
    int ok = 0;
    if (!g_recoil_site || memcmp(g_recoil_site + SH_AI_RECOIL_SITE_MUL, k_ai_recoil_mul, sizeof k_ai_recoil_mul)) return 0;
    __try { *(float *)((uint8_t *)ai + SH_AI_OFF_RECOIL) = alpha; ok = 1; }
    __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* 1 when the game clock has reached the weapon's next-pull time for its
 * active trigger, 0 while it waits, -1 when the demon holds no weapon. */
static int e_weapon_ready(void *ai, int hand)
{
    int v = -1, now;
    uint8_t *w;
    if (!g_fire_decl || !g_slot_table || !gm_clock(&now)) return -1;
    w = weapon_in(ai, hand);
    __try {
        uint8_t *holder = *(uint8_t **)((uint8_t *)ai + SH_AI_OFF_WEAPON_HOLDER);
        if (holder && w) {
            const uint8_t *decl = (const uint8_t *)g_fire_decl(w, *(const int *)(w + SH_AI_OFF_ACTIVE_FIRE));
            if (decl) {
                int type = *(const int *)(decl + SH_AI_DECL_FIRE_TRIGGER), slot;
                if (type >= 0 && type < 12) {
                    slot = g_slot_table[type];
                    if (slot >= -1 && slot < 8)   /* -1 reads the record at +0x30, as the engine does */
                        v = now >= *(const int *)(holder + (size_t)(slot + AI_HOLDER_SLOT_BASE) * 0x10u);
                }
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_aim_point(void *ai, const float pos[3])
{
    int ok = 0, focus;
    if (!g_focus) return 0;
    __try {
        static const int foci[3] = { 0, 2, 3 };   /* as ae_selectAimFocusPoint sets them */
        for (focus = 0; focus < 3; focus++) g_focus(ai, foci[focus], pos, 1, -1, 14);
        ok = 1;
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* ---- path points: the computed path, read by the path length the query calls */

typedef struct path_capture {
    volatile DWORD thread;
    float (*out)[3];             /* malloc'd here: every point of the engine's path */
    int n;
} path_capture;
static path_capture g_capture;

static float plen_detour(void *move_fsm, const uint8_t *path)
{
    if (g_capture.thread && g_capture.thread == GetCurrentThreadId() && path) {
        __try {
            int n = *(const int *)(path + SH_AI_PATH_SEGMENT_COUNT), i, k = 0;
            const uint8_t *seg = *(const uint8_t *const *)(path + SH_AI_PATH_SEGMENTS);
            free(g_capture.out);
            g_capture.out = NULL;
            if (seg && n > 0 && (g_capture.out = (float (*)[3])malloc((size_t)(n + 1) * sizeof *g_capture.out)) != NULL) {
                memcpy(g_capture.out[k++], seg + 4, 12);
                for (i = 0; i < n; i++) memcpy(g_capture.out[k++], seg + (size_t)i * 0x1C + 0x10, 12);
            }
            g_capture.n = k;
        } __except (sh_ai_av_only(GetExceptionCode())) { g_capture.n = 0; }
    }
    return g_plen_orig(move_fsm, path);
}

/* k_threat_prologue and k_plen_prologue: script_api_ai.h, where tests/script_ai_sigs_test.c compares them with the images. */

static int commit_hook(void *target, void *detour, const uint8_t *want, size_t stolen, void **orig, int *failed,
                       const char *what)
{
    void *tramp;
    if (*orig && hook_is_installed(*orig)) return 1;
    if (*failed || !target) return 0;
    if (memcmp(target, want, stolen)) {
        *failed = 1;
        ai_log("Mod scripts: %s is unavailable in this session: the game function it needs is not the expected one "
               "(another tool may have changed it).", what);
        return 0;
    }
    tramp = hook_prepare(target, detour, stolen);
    if (!tramp) {
        *failed = 1;
        ai_log("Mod scripts: %s is unavailable in this session; the hook could not be prepared (%s).", what,
               hook_last_failure());
        return 0;
    }
    *orig = tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) *orig = NULL;
        *failed = 1;
        ai_log("Mod scripts: %s is unavailable in this session; the hook could not be installed.", what);
        return 0;
    }
    ai_log("SCRIPTS: %s hook installed at %p", what, target);
    return 1;
}

static int e_path_points(void *ai, const float goal[3], int key, float (**out)[3], int *n, float *length)
{
    int st;
    *n = 0;
    *out = NULL;
    if (!commit_hook((void *)g_plen_target, (void *)plen_detour, k_plen_prologue, SH_AI_PATH_LENGTH_STOLEN, (void **)&g_plen_orig,
                     &g_plen_failed, "path_points"))
        return -1;
    g_capture.out = NULL;
    g_capture.n = 0;
    g_capture.thread = GetCurrentThreadId();
    st = e_path(ai, goal, key, length);
    g_capture.thread = 0;
    if (st == 0) { *out = g_capture.out; *n = g_capture.n; }
    else free(g_capture.out);
    g_capture.out = NULL;
    return st;
}

/* ---- the threat table: a blocked reaction's rows are refused */

static uint64_t threat_row_detour(void *threat, void *actor, const uint8_t *row, int64_t state, uint64_t a5,
                                  uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11)
{
    if (actor && row) {
        int reaction = -1, now = 0;
        __try { reaction = *(const int *)(row + SH_AI_THREAT_ROW_REACTION); } __except (sh_ai_av_only(GetExceptionCode())) { reaction = -1; }
        if (reaction > 0 && gm_clock(&now) && sh_ai_blocked(actor, spawn_id_of(actor), reaction, now)) return 0;
    }
    return g_threat_orig(threat, actor, row, state, a5, a6, a7, a8, a9, a10, a11);
}

static int e_block_pain(void *ai, int reaction, int ms)
{
    int now;
    if (!commit_hook((void *)g_threat_target, (void *)threat_row_detour, k_threat_prologue, SH_AI_THREAT_STOLEN,
                     (void **)&g_threat_orig,
                     &g_threat_failed, "block_pain"))
        return 0;
    if (!gm_clock(&now)) return 0;
    return sh_ai_block_set(ai, spawn_id_of(ai), reaction, now + ms);
}

/* ---- the pain string: interned by the engine, put in the request by the stub */

/* The engine's interned atom of each pain string asked for (the engine keeps
 * them for the session); the list grows. */
static struct ai_interned { char *text; const char *atom; } *g_interned;
static int g_ninterned, g_cinterned;

/* Called by the stub on the pain request's thread: the demon's string or NULL. */
static const char *pain_fetch(void *ai)
{
    return sh_ai_pain_string_get(ai, spawn_id_of(ai));
}

static int commit_pain_stub(void)
{
    DWORD old;
    if (g_pain_tramp && hook_is_installed(g_pain_tramp)) return 1;
    if (g_pain_failed || !g_pain_site || !g_intern) return 0;
    if (memcmp(g_pain_site, k_ai_pain_stolen, SH_AI_PAIN_STUB_STOLEN)) {
        g_pain_failed = 1;
        ai_log("Mod scripts: pain_string is unavailable in this session: the game's pain request is not the expected "
               "one (another tool may have changed it).");
        return 0;
    }
    g_pain_stub = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_pain_stub) { g_pain_failed = 1; return 0; }
    g_pain_tramp = hook_prepare(g_pain_site, g_pain_stub, SH_AI_PAIN_STUB_STOLEN);
    if (!g_pain_tramp ||
        !sh_ai_pain_stub_build(g_pain_stub, 4096, (const void *)pain_fetch, g_pain_tramp) ||
        !VirtualProtect(g_pain_stub, 4096, PAGE_EXECUTE_READ, &old)) {
        g_pain_failed = 1;
        ai_log("Mod scripts: pain_string is unavailable in this session; the hook could not be prepared (%s).",
               hook_last_failure());
        return 0;
    }
    FlushInstructionCache(GetCurrentProcess(), g_pain_stub, 4096);
    if (hook_commit(g_pain_tramp) != B2_PATCH_OK) {
        if (hook_unpatch(g_pain_tramp)) g_pain_tramp = NULL;
        g_pain_failed = 1;
        ai_log("Mod scripts: pain_string is unavailable in this session; the hook could not be installed.");
        return 0;
    }
    ai_log("SCRIPTS: pain_string hook installed at %p", (void *)g_pain_site);
    return 1;
}

/* The engine's atom of `text` (its interned string: the engine compares names
 * by this pointer), or NULL. */
static const char *atom_of(const char *text)
{
    const char *atom = NULL;
    int i;
    if (!g_intern || !text) return NULL;
    for (i = 0; i < g_ninterned; i++)
        if (!strcmp(g_interned[i].text, text)) { atom = g_interned[i].atom; break; }
    if (!atom) {
        char *copy = _strdup(text);
        __try { g_intern(&atom, text); } __except (sh_ai_av_only(GetExceptionCode())) { atom = NULL; }
        if (!atom) { free(copy); return NULL; }
        if (copy && g_ninterned == g_cinterned) {
            int cap = g_cinterned ? g_cinterned * 2 : 16;
            void *grown = realloc(g_interned, (size_t)cap * sizeof *g_interned);
            if (grown) { g_interned = grown; g_cinterned = cap; }
        }
        if (copy && g_ninterned < g_cinterned) {
            g_interned[g_ninterned].text = copy;
            g_interned[g_ninterned].atom = atom;
            g_ninterned++;
        } else {
            free(copy);   /* not kept: the next call interns it again, as the engine allows */
        }
    }
    return atom;
}

static int e_pain_string(void *ai, const char *text)
{
    const char *atom;
    if (!text) return sh_ai_pain_string_set(ai, spawn_id_of(ai), NULL);
    if (!commit_pain_stub()) return 0;
    atom = atom_of(text);
    if (!atom) return 0;
    return sh_ai_pain_string_set(ai, spawn_id_of(ai), atom);
}

/* ---- the laser targeter's lasers */

void *sh_script_combat_decl(const char *type, const char *name);   /* script_api_render_combat.c: a loaded decl by type and name */

typedef void (*ai_laser_fn)(void *component, const char **name);
static ai_laser_fn g_laser_add, g_laser_remove;

static int laser_call(ai_laser_fn fn, uint8_t *comp, const char *atom, void **slot, void *ribbon)
{
    void *own = slot ? *slot : NULL;
    int v = -1;
    if (ribbon && slot) *slot = ribbon;       /* the add reads the ribbon from the decl */
    __try { fn(comp, &atom); v = 1; } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    if (ribbon && slot) *slot = own;
    return v;
}

static int e_laser_add(void *ai, const char *tag, const char *ribbon)
{
    const char *atom;
    void *decl = NULL;
    uint8_t *comp = NULL, *cdecl_ = NULL;
    if (!g_laser_add) return -1;
    if (ribbon && !(decl = sh_script_combat_decl("ribbon", ribbon))) return -2;
    if (!(atom = atom_of(tag))) return -1;
    __try {
        comp = *(uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_LASER_COMPONENT);
        if (comp) cdecl_ = *(uint8_t * const *)(comp + SH_AI_LASER_COMP_DECL);
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    if (!comp) return 0;
    if (!cdecl_) return -1;
    /* an entry of this name keeps its ribbon through the add, so it is made anew */
    if (g_laser_remove) laser_call(g_laser_remove, comp, atom, NULL, NULL);
    return laser_call(g_laser_add, comp, atom, (void **)(cdecl_ + SH_AI_LASER_DECL_RIBBON), decl);
}

static int e_laser_remove(void *ai, const char *tag)
{
    const char *atom;
    uint8_t *comp = NULL;
    if (!g_laser_remove || !(atom = atom_of(tag))) return -1;
    __try { comp = *(uint8_t * const *)((const uint8_t *)ai + SH_AI_OFF_LASER_COMPONENT); }
    __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    if (!comp) return 0;
    return laser_call(g_laser_remove, comp, atom, NULL, NULL);
}

/* ---- rear footsteps: the table of a rear foot */

typedef void *(*ai_foot_table_fn)(void *actor, int foot);
static ai_foot_table_fn g_foot_target, g_foot_orig;
static int g_foot_failed;

/* One record per demon that named rear tables (pairs of decl pointers, which outlive the map). The detour
 * reads it on the game's threads without a lock, so it never moves and is sized like the parked list. */
#define AI_FOOT_PAIRS 8      /* the gait tables an actor has: walk, slow walk, crouch, sprint and their friendly forms */
typedef struct {
    void *volatile ai;
    volatile LONG spawn_id;
    void *volatile front[AI_FOOT_PAIRS];
    void *volatile rear[AI_FOOT_PAIRS];
} ai_foot_rec;
static ai_foot_rec g_foot[AI_PARKED_MAX];
static volatile LONG g_foot_used;

static void *foot_table_detour(void *actor, int foot)
{
    void *table = g_foot_orig(actor, foot);
    if (table && (foot == 2 || foot == 3)) {
        int i, k, used = (int)g_foot_used;
        for (i = 0; i < used; i++) {
            if (g_foot[i].ai != actor) continue;
            if (spawn_id_of(actor) != (uint32_t)g_foot[i].spawn_id) break;
            for (k = 0; k < AI_FOOT_PAIRS; k++)
                if (g_foot[i].front[k] == table && g_foot[i].rear[k]) return g_foot[i].rear[k];
            break;
        }
    }
    return table;
}

/* A blend may skip a front foot's event (ae_leftFoot and ae_rightFoot carry EVENTFLAG_CANSKIP) but not a rear
 * foot's, so a blended walk would play the rear table several times a step. The rear events take the front
 * feet's skip bit, once. */
#define AI_EVENTFLAG_CANSKIP 1
static void rear_feet_skip_as_front(void)
{
    static volatile LONG done;
    const sh_script_engine *e = sh_script_api_engine();
    int front;
    if (done || !e || !e->event_flags) return;
    front = e->event_flags("ae_leftFoot", 0);
    if (front < 0) return;
    if (front & AI_EVENTFLAG_CANSKIP) {
        e->event_flags("ae_leftRearFoot", AI_EVENTFLAG_CANSKIP);
        e->event_flags("ae_rightRearFoot", AI_EVENTFLAG_CANSKIP);
    }
    InterlockedExchange(&done, 1);
}

static int e_rear_footsteps(void *ai, const char *front, const char *rear)
{
    void *f = sh_script_combat_decl("projectileImpactEffect", front);
    void *r = sh_script_combat_decl("projectileImpactEffect", rear);
    uint32_t id = spawn_id_of(ai);
    int i, k, slot = -1, used = (int)g_foot_used;
    if (!f || !r) return -2;
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return -1;
    rear_feet_skip_as_front();
    if (!commit_hook((void *)g_foot_target, (void *)foot_table_detour, k_ai_foot_prologue, SH_AI_FOOT_STOLEN,
                     (void **)&g_foot_orig, &g_foot_failed, "rear_footsteps"))
        return -1;
    for (i = 0; i < used; i++) {
        void *p = g_foot[i].ai;
        if (p == ai && (uint32_t)g_foot[i].spawn_id == id) { slot = i; break; }
        if (slot < 0 && !sh_ai_record_entity(p, (uint32_t)g_foot[i].spawn_id)) slot = i;
    }
    if (i == used && slot < 0 && used < AI_PARKED_MAX) slot = used;
    if (slot < 0) return -1;
    if (g_foot[slot].ai != ai || (uint32_t)g_foot[slot].spawn_id != id) {
        g_foot[slot].ai = NULL;
        for (k = 0; k < AI_FOOT_PAIRS; k++) { g_foot[slot].front[k] = NULL; g_foot[slot].rear[k] = NULL; }
        InterlockedExchange(&g_foot[slot].spawn_id, (LONG)id);
    }
    for (k = 0; k < AI_FOOT_PAIRS; k++) if (g_foot[slot].front[k] == f || !g_foot[slot].front[k]) break;
    if (k == AI_FOOT_PAIRS) return -1;
    InterlockedExchangePointer((PVOID volatile *)&g_foot[slot].rear[k], r);
    InterlockedExchangePointer((PVOID volatile *)&g_foot[slot].front[k], f);
    InterlockedExchangePointer((PVOID volatile *)&g_foot[slot].ai, ai);
    if (slot >= used) InterlockedExchange(&g_foot_used, slot + 1);
    return 1;
}

/* ---- wound hides: the meshes that go when a gore wound is shown */

typedef void (*ai_show_wound_fn)(void *gore, void **row);
typedef int (*ai_mesh_index_fn)(void *model, const char *name);
typedef void (*ai_mesh_hide_fn)(void *model, int index);
static ai_show_wound_fn g_wound_target, g_wound_orig;
static ai_mesh_index_fn g_mesh_index;
static ai_mesh_hide_fn g_mesh_hide;
static int g_wound_failed;

/* A game thread retains a complete row while displaying the wound. */
typedef struct ai_wound_row {
    struct ai_wound_row *next;
    void *ai, *wound;
    uint32_t spawn_id;
    LONG refs;
    int n;
    int index[];
} ai_wound_row;

static SRWLOCK g_wound_lock = SRWLOCK_INIT;
static ai_wound_row *g_wounds;

static void wound_meshes_release(ai_wound_row *row)
{
    if (row && InterlockedDecrement(&row->refs) == 0) free(row);
}

void sh_ai_wound_meshes_remove(uint32_t spawn_id)
{
    ai_wound_row **link, *row;
    AcquireSRWLockExclusive(&g_wound_lock);
    link = &g_wounds;
    while ((row = *link) != NULL) {
        if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || row->spawn_id == spawn_id) {
            *link = row->next;
            wound_meshes_release(row);
        } else {
            link = &row->next;
        }
    }
    ReleaseSRWLockExclusive(&g_wound_lock);
}

static ai_wound_row *wound_meshes_find(void *owner, uint32_t id, void *wound)
{
    ai_wound_row *row;
    AcquireSRWLockShared(&g_wound_lock);
    for (row = g_wounds; row; row = row->next) {
        if (row->ai == owner && row->spawn_id == id && row->wound == wound) {
            InterlockedIncrement(&row->refs);
            break;
        }
    }
    ReleaseSRWLockShared(&g_wound_lock);
    return row;
}

/* The owner of the gore component whose ShowWound runs on this thread: the
 * breakables the wound spawns are thrown in its frame (destructible). */
static __declspec(thread) void *t_wound_owner;
static __declspec(thread) void *t_wound_node;

static void show_wound_detour(void *gore, void **row)
{
    void *wound = NULL, *owner = NULL, *was = t_wound_owner, *previous_node = t_wound_node;
    ai_wound_row *meshes = NULL;
    __try {
        t_wound_owner = gore ? *(void * const *)((const uint8_t *)gore + SH_AI_GORE_OWNER) : NULL;
        t_wound_node = row ? *row : NULL;
    } __except (sh_ai_av_only(GetExceptionCode())) { t_wound_owner = NULL; t_wound_node = NULL; }
    g_wound_orig(gore, row);
    t_wound_owner = was;
    t_wound_node = previous_node;
    __try {
        if (gore && row && *row) {
            /* the row's first word is its gore node (woundData_t.woundNode), not the wound: the wound is the
             * node's areaWoundDecl (the engine's lookup VK 0x1406E8AB0 returns it unless a weaponSpecific row
             * names the damage decl; a ported demon's nodes have none) */
            wound = *(void * const *)((const uint8_t *)*row + SH_AI_GORE_NODE_WOUND);
            owner = *(void * const *)((const uint8_t *)gore + SH_AI_GORE_OWNER);
        }
        if (wound && owner) {
            int i;
            void *model = *(void * const *)((const uint8_t *)owner + SH_AI_OFF_MODEL);
            if (model) meshes = wound_meshes_find(owner, spawn_id_of(owner), wound);
            if (meshes) for (i = 0; i < meshes->n; i++) g_mesh_hide(model, meshes->index[i]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { }
    wound_meshes_release(meshes);
}

static int ensure_wound_display(void)
{
    return g_wound_target && commit_hook((void *)g_wound_target, (void *)show_wound_detour,
        k_ai_wound_prologue, SH_AI_WOUND_STOLEN, (void **)&g_wound_orig, &g_wound_failed, "wound display");
}

static int e_wound_hides(void *ai, const char *wound, const char *const *meshes, int n)
{
    void *decl = sh_script_combat_decl("gorewounds", wound);
    uint32_t id = spawn_id_of(ai);
    ai_wound_row *row, *old, **link;
    void *model = NULL;
    int i;
    if (!decl) return -2;
    if (id == SH_SCRIPT_SPAWN_ID_NONE || !g_mesh_index || !g_mesh_hide || n < 0 ||
        (size_t)n > (SIZE_MAX - sizeof *row) / sizeof row->index[0]) return -1;
    __try { model = *(void * const *)((const uint8_t *)ai + SH_AI_OFF_MODEL); }
    __except (EXCEPTION_EXECUTE_HANDLER) { model = NULL; }
    if (!model) return -1;
    row = (ai_wound_row *)malloc(sizeof *row + (size_t)n * sizeof row->index[0]);
    if (!row) return -1;
    row->ai = ai;
    row->spawn_id = id;
    row->wound = decl;
    row->refs = 1;
    row->n = n;
    for (i = 0; i < n; i++) {
        __try { row->index[i] = g_mesh_index(model, meshes[i]); }
        __except (EXCEPTION_EXECUTE_HANDLER) { row->index[i] = -1; }
        if (row->index[i] < 0) { free(row); return -3; }
    }
    if (!ensure_wound_display()) {
        free(row);
        return -1;
    }
    AcquireSRWLockExclusive(&g_wound_lock);
    for (link = &g_wounds; (old = *link) != NULL; link = &old->next)
        if (old->ai == ai && old->spawn_id == id && old->wound == decl) break;
    row->next = old ? old->next : NULL;
    *link = row;
    ReleaseSRWLockExclusive(&g_wound_lock);
    wound_meshes_release(old);
    return 1;
}

/* Both renderers call the visual handler here after ShowWound has accepted the actual wound declaration. */
typedef uintptr_t (*ai_wound_visuals_fn)(void *, void *, unsigned char);
static ai_wound_visuals_fn g_visuals_orig;
static const void *g_wound_visual_return;
static int g_visuals_failed;

static uintptr_t wound_visuals_detour(void *gore, void *wound, unsigned char show)
{
    void *owner;
    int effect;
    const void *site = _ReturnAddress();
    uintptr_t result = g_visuals_orig(gore, wound, show);
    if (!gore || !wound || !show || site != g_wound_visual_return) return result;
    __try {
        owner = *(void * const *)((const uint8_t *)gore + SH_AI_GORE_OWNER);
        if (owner) {
            uint32_t id = spawn_id_of(owner);
            sh_script_handle actor;
            int recipient;
            sh_wound_sphere_accept(owner, id, wound);
            effect = sh_ai_wound_effect_at(owner, id, wound, show, site, g_wound_visual_return);
            if (effect >= 0) sh_script_combat_start_owner_fx(owner, effect);
            if (t_wound_node && t_wound_owner == owner && (recipient = sh_script_wound_recipient(id, &actor)) >= 0) {
                const char *name = sh_script_reflect_name_of(t_wound_node);
                if (name && *name) sh_script_queue_post(recipient, SH_SCRIPT_EV_WOUND, actor, 0, 0, 0.0f, name, NULL);
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { }
    return result;
}

static int install_wound_effect(void)
{
    static const unsigned char before[] = {0x41,0xb0,0x01,0x48,0x8b,0xcb,0x48,0x8b,0xd5,0xe8};
    static const unsigned char after[] = {0x48,0x8b,0x94,0x24,0xb0,0,0,0};
    static const unsigned char prologue[] = {0x40,0x53,0x55,0x56,0x48,0x81,0xec,0xb0,0,0,0,0x48,0x8b,0x05};
    const uint8_t *site, *target;
    void *trampoline;
    sh_patch_status status;
    if (g_visuals_orig && hook_is_installed((void *)g_visuals_orig)) return 1;
    if (!g_wound_target || g_visuals_failed) return 0;
    site = (const uint8_t *)g_wound_target + 0x32e;
    if (memcmp(site - 9, before, sizeof before) || memcmp(site + 5, after, sizeof after)) return 0;
    target = site + 5 + rel32_at(site + 1);
    if (memcmp(target, prologue, sizeof prologue)) return 0;
    trampoline = hook_prepare_rip_load((void *)target, wound_visuals_detour, 18, 11);
    if (!trampoline) {
        ai_log("Mod scripts: wound_effect registration failed: %s.", hook_last_failure());
        return 0;
    }
    g_wound_visual_return = site + 5;
    g_visuals_orig = (ai_wound_visuals_fn)trampoline;
    status = hook_commit(trampoline);
    if (status == B2_PATCH_OK) return 1;
    if (hook_unpatch(trampoline)) g_visuals_orig = NULL;
    else g_visuals_failed = 1;
    ai_log("Mod scripts: wound_effect registration failed: %s.", sh_patch_status_str(status));
    return 0;
}

static int enable_wound_observer(void)
{
    return ensure_wound_display() && install_wound_effect();
}

static int e_wound_effect(void *ent, const char *name, const char *condition)
{
    void *wound = sh_script_combat_decl("gorewounds", name);
    int effect = sh_script_combat_fx_condition(condition);
    uint32_t id = spawn_id_of(ent);
    if (!wound) return -2;
    if (effect < 0) return -3;
    if (id == SH_SCRIPT_SPAWN_ID_NONE || !install_wound_effect()) return -1;
    return sh_ai_set_wound_effect(ent, id, wound, effect) ? 1 : -1;
}

typedef void (*sphere_contact_fn)(void *, const void *, const void *, const void *, float, const void *,
                                  const void *, const void *, const void *, uint32_t, int, int, int, int, int);
static sphere_contact_fn g_sphere_target, g_sphere_contact;
static int g_sphere_failed;

static void sphere_contact(void *hit, const void *shape, const void *from, const void *to, float radius,
                           const void *trace_axis, const void *joints, const void *origin, const void *axis,
                           uint32_t spawn_id, int physics_id, int body_id, int self_id, int mask, int override)
{
    sh_wound_sphere_lease lease;
    const void *view = sh_wound_sphere_borrow(spawn_id, shape, &lease);
    __try {
        g_sphere_contact(hit, view, from, to, radius, trace_axis, joints, origin, axis,
                         spawn_id, physics_id, body_id, self_id, mask, override);
    } __finally { sh_wound_sphere_return(&lease); }
}

static int e_wound_disables_hit_group(void *actor, const char *name, const char *group)
{
    void *wound = sh_script_combat_decl("gorewounds", name);
    uint32_t id = spawn_id_of(actor);
    if (!wound) return -2;
    if (!g_sphere_target || id == SH_SCRIPT_SPAWN_ID_NONE || !install_wound_effect() ||
        !commit_hook((void *)g_sphere_target, sphere_contact, k_ai_sphere_prologue, SH_AI_SPHERE_STOLEN,
                     (void **)&g_sphere_contact, &g_sphere_failed, "animated hit groups")) return -1;
    return sh_wound_sphere_rule(actor, id, wound, group) ? 1 : -1;
}

/* ---- posed legs: the rig's targets and poles from the clips' own legs */

typedef void (*ai_rig_entry_fn)(void *runtime, void *ctx, char align);
typedef uint64_t (*ai_rig_solve_fn)(const float *hip, const float *parent_q, const void *leg, const float *target,
                                    float *thigh_q, float *shin_q);
static ai_rig_entry_fn g_rig_target, g_rig_orig;
static ai_rig_solve_fn g_rig_solve;
static const void *g_rig_eval;
static uint32_t g_rig_model_off, g_rig_anim_off;
static int g_rig_failed;

/* One record per demon that asked, found by its rig runtime on the pose
 * jobs' threads without a lock, so it never moves; the runtime is set last
 * and cleared first. A frame step drops the record of a demon that is gone. */
typedef struct {
    void *volatile ai;
    volatile LONG spawn_id;
    void *volatile runtime;
} ai_legs_rec;
static ai_legs_rec g_legs[AI_PARKED_MAX];
static volatile LONG g_legs_used;

static void *rig_runtime_of(void *ai)
{
    void *rt = NULL;
    __try {
        const uint8_t *model = *(const uint8_t * const *)((const uint8_t *)ai + g_rig_model_off);
        const uint8_t *anim = model ? *(const uint8_t * const *)(model + g_rig_anim_off) : NULL;
        if (anim) rt = *(void * const *)(anim + SH_AI_RIG_ANIM_RUNTIME);
    } __except (EXCEPTION_EXECUTE_HANDLER) { rt = NULL; }
    return rt;
}

static int rig_solve_plain(void *leg, const float hip[3], const float parent_q[4], const float target[3],
                           const float target_q[4], float thigh_q[4])
{
    __declspec(align(16)) float at[4], pq[4], want[12], thigh[4], shin[4];
    memcpy(at, hip, 3 * sizeof(float)); at[3] = 0;
    memcpy(pq, parent_q, sizeof pq);
    memcpy(want, target, 3 * sizeof(float));
    memcpy(want + 3, target_q, 4 * sizeof(float));
    want[7] = 0; want[8] = 0; want[9] = 0; want[10] = 1; want[11] = 0;   /* no swivel */
    g_rig_solve(at, pq, leg, want, thigh, shin);
    memcpy(thigh_q, thigh, sizeof thigh);
    return 1;
}

/* Every leg of the runtime's two-bone components: posed (pose given) or only
 * counted (pose NULL). Caller guards the reads. */
static int rig_legs_walk(void *runtime, const sh_ai_leg_pose *pose)
{
    const uint8_t *engine = *(const uint8_t * const *)((const uint8_t *)runtime + SH_AI_RIG_RUNTIME_ENGINE);
    const uint8_t *blocks;
    int nblocks, b, legs = 0;
    if (!engine) return 0;
    blocks = *(const uint8_t * const *)(engine + SH_AI_RIG_ENGINE_BLOCKS);
    nblocks = *(const int32_t *)(engine + SH_AI_RIG_ENGINE_COUNT);
    if (!blocks || nblocks <= 0 || nblocks > 64) return 0;
    for (b = 0; b < nblocks; b++) {
        const uint8_t *block = blocks + (size_t)b * SH_AI_RIG_BLOCK_SIZE;
        const uint8_t *parts = *(const uint8_t * const *)(block + SH_AI_RIG_BLOCK_PARTS);
        int nparts = *(const int32_t *)(block + SH_AI_RIG_BLOCK_COUNT), k;
        if ((block[SH_AI_RIG_BLOCK_SKIP] & 1) || !parts || nparts <= 0 || nparts > 256) continue;
        for (k = 0; k < nparts; k++) {
            const uint8_t *part = parts + (size_t)k * SH_AI_RIG_PART_SIZE;
            void **object = *(void ** const *)part;
            uint8_t *leg = *(uint8_t * const *)(part + 8);
            int n = *(const int32_t *)(part + 0x10), i;
            if (!object || !leg || n <= 0 || n > 64) continue;
            if ((*(void ** const *)object)[SH_AI_RIG_PART_EVAL_SLOT] != g_rig_eval) continue;
            for (i = 0; i < n; i++, leg += SH_AI_RIG_LEG_SIZE) {
                legs++;
                if (pose) {
                    sh_ai_leg_joints j;
                    j.parent = (int)(*(const uint32_t *)(leg + SH_AI_RIG_LEG_PARENT) & 0xFFFFFFu);
                    j.target = (int)(*(const uint32_t *)(leg + SH_AI_RIG_LEG_TARGET) & 0xFFFFFFu);
                    j.pole = (int)(*(const uint32_t *)(leg + SH_AI_RIG_LEG_POLE) & 0xFFFFFFu);
                    j.hip = (int)(*(const uint32_t *)(leg + SH_AI_RIG_LEG_HIP) & 0xFFFFFFu);
                    j.thigh = (int)(*(const uint32_t *)(leg + SH_AI_RIG_LEG_THIGH) & 0xFFFFFFu);
                    j.foot = (int)(*(const uint32_t *)(leg + SH_AI_RIG_LEG_FOOT) & 0xFFFFFFu);
                    (void)sh_ai_posed_leg(pose, &j, rig_solve_plain, leg);
                }
            }
        }
    }
    return legs;
}

static void rig_entry_detour(void *runtime, void *ctx, char align)
{
    __try {
        int i, used = (int)g_legs_used;
        for (i = 0; i < used; i++) {
            void *ai;
            const uint8_t *pose;
            sh_ai_leg_pose p;
            if (g_legs[i].runtime != runtime) continue;
            ai = sh_ai_record_entity(g_legs[i].ai, (uint32_t)g_legs[i].spawn_id);
            if (!ai || !ctx || rig_runtime_of(ai) != runtime) break;
            pose = *(const uint8_t * const *)((const uint8_t *)ctx + SH_AI_RIG_CTX_POSE);
            if (!pose) break;
            p.parents = *(const int16_t * const *)(pose + SH_AI_RIG_POSE_PARENTS);
            p.joints = *(const int32_t *)(pose + SH_AI_RIG_POSE_JOINTS);
            p.lt = *(uint8_t * const *)(pose + SH_AI_RIG_POSE_LT);
            p.lq = *(uint8_t * const *)(pose + SH_AI_RIG_POSE_LQ);
            p.lt_stride = *(const int32_t *)(pose + SH_AI_RIG_POSE_LT_STRIDE);
            p.lq_stride = *(const int32_t *)(pose + SH_AI_RIG_POSE_LQ_STRIDE);
            (void)rig_legs_walk(runtime, &p);
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { }
    g_rig_orig(runtime, ctx, align);
}

/* Each frame, on the game's thread: a record whose demon is gone stops
 * answering before another animation can be given its rig runtime. */
static void posed_legs_step(void)
{
    int i, used = (int)g_legs_used;
    for (i = 0; i < used; i++) {
        void *ai = g_legs[i].ai;
        if (!ai) continue;
        if (!sh_ai_record_entity(ai, (uint32_t)g_legs[i].spawn_id) || rig_runtime_of(ai) != g_legs[i].runtime) {
            InterlockedExchangePointer((PVOID volatile *)&g_legs[i].runtime, NULL);
            InterlockedExchangePointer((PVOID volatile *)&g_legs[i].ai, NULL);
        }
    }
}

static int e_posed_legs(void *ai)
{
    uint32_t id = spawn_id_of(ai);
    void *rt = rig_runtime_of(ai);
    int i, slot = -1, used = (int)g_legs_used, legs = 0;
    if (id == SH_SCRIPT_SPAWN_ID_NONE || !g_rig_solve || !g_rig_eval) return -1;
    if (!rt) return 0;
    __try { legs = rig_legs_walk(rt, NULL); } __except (EXCEPTION_EXECUTE_HANDLER) { legs = 0; }
    if (legs <= 0) return 0;
    if (!commit_hook((void *)g_rig_target, (void *)rig_entry_detour, k_ai_rig_prologue, SH_AI_RIG_STOLEN,
                     (void **)&g_rig_orig, &g_rig_failed, "posed_legs"))
        return -1;
    for (i = 0; i < used; i++) {
        void *p = g_legs[i].ai;
        if (p == ai && (uint32_t)g_legs[i].spawn_id == id) { slot = i; break; }
        if (slot < 0 && !sh_ai_record_entity(p, (uint32_t)g_legs[i].spawn_id)) slot = i;
    }
    if (i == used && slot < 0 && used < AI_PARKED_MAX) slot = used;
    if (slot < 0) return -1;
    InterlockedExchangePointer((PVOID volatile *)&g_legs[slot].runtime, NULL);
    InterlockedExchange(&g_legs[slot].spawn_id, (LONG)id);
    InterlockedExchangePointer((PVOID volatile *)&g_legs[slot].ai, ai);
    InterlockedExchangePointer((PVOID volatile *)&g_legs[slot].runtime, rt);
    if (slot >= used) InterlockedExchange(&g_legs_used, slot + 1);
    sh_script_api_on_frame(posed_legs_step);
    return 1;
}

/* ---- fk reference pose (script_api_ai.h, "The fk reference pose") */

typedef void (*ai_fkref_fn)(void *ai, const void *address, intptr_t effector, void *out);
typedef void *(*ai_web_leaf_fn)(void *web);
static ai_fkref_fn g_fkref_target, g_fkref_orig;
static ai_web_leaf_fn g_leaf_target, g_leaf_orig;
static int g_fkref_failed, g_leaf_failed;
typedef struct {
    void *volatile ai;
    volatile LONG spawn_id;
} ai_fkref_rec;
static ai_fkref_rec g_fkref[AI_PARKED_MAX];
static volatile LONG g_fkref_used;
/* Set by the reference pose of a named demon's effector that names an
 * animation, for its own first call of the web's current leaf (made before
 * any other call of that function); cleared by that call or on return. */
static __declspec(thread) int t_fkref_no_leaf;

static void *web_leaf_detour(void *web)
{
    if (t_fkref_no_leaf) {
        t_fkref_no_leaf = 0;
        return NULL;
    }
    return g_leaf_orig(web);
}

static void fkref_detour(void *ai, const void *address, intptr_t effector, void *out)
{
    int i, used = (int)g_fkref_used, named = 0;
    for (i = 0; ai && i < used; i++) {
        if (g_fkref[i].ai != ai) continue;
        if (spawn_id_of(ai) == (uint32_t)g_fkref[i].spawn_id) {
            __try { named = sh_ai_fk_reference_named(address, (int)effector); }
            __except (EXCEPTION_EXECUTE_HANDLER) { named = 0; }
        }
        break;
    }
    t_fkref_no_leaf = named;
    g_fkref_orig(ai, address, effector, out);
    t_fkref_no_leaf = 0;
}

/* The web's interruptBlend, written after the order's event returned (the
 * script events run their animator call at once: the web's update, later in
 * the frame, reads it). Only a value of the enum is replaced. */
static int e_interrupt_blend(void *ai, int mode)
{
    int v = -1;
    if (!ai || mode < SH_AI_INTR_BLEND_NO || mode > SH_AI_INTR_BLEND_MULTI) return -1;
    __try {
        int32_t *p = (int32_t *)((uint8_t *)ai + SH_AI_OFF_WEB_ANIMATOR + SH_AI_AW_INTERRUPT_BLEND);
        if (*p >= SH_AI_INTR_BLEND_NO && *p <= SH_AI_INTR_BLEND_MULTI) { *p = mode; v = 1; }
    } __except (sh_ai_av_only(GetExceptionCode())) { v = -1; }
    return v;
}

static int e_fk_reference_pose(void *ai)
{
    uint32_t id = spawn_id_of(ai);
    int i, slot = -1, used = (int)g_fkref_used;
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return -1;
    if (!commit_hook((void *)g_leaf_target, (void *)web_leaf_detour, k_ai_leaf_prologue, SH_AI_LEAF_STOLEN,
                     (void **)&g_leaf_orig, &g_leaf_failed, "fk_reference_pose (web leaf)"))
        return -1;
    if (!commit_hook((void *)g_fkref_target, (void *)fkref_detour, k_ai_fkref_prologue, SH_AI_FKREF_STOLEN,
                     (void **)&g_fkref_orig, &g_fkref_failed, "fk_reference_pose"))
        return -1;
    for (i = 0; i < used; i++) {
        void *p = g_fkref[i].ai;
        if (p == ai && (uint32_t)g_fkref[i].spawn_id == id) return 1;
        if (slot < 0 && !sh_ai_record_entity(p, (uint32_t)g_fkref[i].spawn_id)) slot = i;
    }
    if (slot < 0 && used < AI_PARKED_MAX) slot = used;
    if (slot < 0) return -1;
    InterlockedExchangePointer((PVOID volatile *)&g_fkref[slot].ai, NULL);
    InterlockedExchange(&g_fkref[slot].spawn_id, (LONG)id);
    InterlockedExchangePointer((PVOID volatile *)&g_fkref[slot].ai, ai);
    if (slot >= used) InterlockedExchange(&g_fkref_used, slot + 1);
    return 1;
}

/* ---- destructibles: a gore breakable of a def named with destructible() */

int sh_companions_def_chain(void *entity, const char **names, int cap);   /* companion_engine.c */

typedef char (*ai_brk_gore_fn)(void *mgr, void *brk, const float *tag, const float *axis, const float *pos,
                               const float *dir, const float *falloff, void *gore_behavior);
typedef void (*ai_brk_break_fn)(void *brk, uint64_t zero);
typedef void (*ai_fxphys_place_fn)(void *broadphase, void *entry, const float *pos, const float *axis, void *zero);
typedef const float *(*ai_phys_vec_fn)(void *physics, int id);
static ai_brk_gore_fn g_brkg_target, g_brkg_orig;
static ai_brk_break_fn g_brk_break;
static ai_fxphys_place_fn g_fxphys_place;
static int g_brkg_failed;
static volatile LONG g_dd_seed = 0x2545F491;

static float dd_rand(void *state)
{
    (void)state;   /* an LCG of the game's kind; the draws need not be the game's own */
    return (float)(((uint32_t)InterlockedExchange(&g_dd_seed, (LONG)((uint32_t)g_dd_seed * 1664525u + 1013904223u))
                    >> 8) & 0xFFFFFF) / 16777216.0f;
}

static int dd_phys_vec(void *ent, size_t slot, float *out, int n)
{
    void *phys = *(void **)((uint8_t *)ent + SH_AI_OFF_PHYSICS);
    ai_phys_vec_fn get = (ai_phys_vec_fn)sh_ai_vfn(phys, slot);
    const float *v = get ? get(phys, 0) : NULL;
    if (!v) return 0;
    memcpy(out, v, (size_t)n * sizeof *out);
    return 1;
}

/* Breaks the breakable as the game does, puts every piece back where the model places it (the break moves each
 * up to 20 units an axis and turns it), then gives each Eternal's velocity and spin as momentum (mass x velocity,
 * world inertia x spin). `add`: on top of the game's own hit (a decl that takes the external force). */
static void destruct_activate(void *brk, const sh_ai_destruct_spec *spec, void *owner, const float *hit, int add)
{
    uint8_t *phys = (uint8_t *)brk + SH_AI_BRK_PHYSICS, **bodies;
    float (*lpos)[3] = NULL, (*lax)[9] = NULL, org[3], ax[9], oorg[3], ext[3] = { 0, 0, 1 };
    int i, n, fresh;
    bodies = *(uint8_t ***)(phys + SH_AI_FXB_BODIES);
    n = *(const int *)(phys + SH_AI_FXB_BODIES + 8);
    /* the explosion fx the break starts draws its render parm items on these pieces, as Eternal's on its
     * destructible's render entity */
    (void)sh_ai_destruct_fx_model(phys);
    if (!bodies || n <= 0) { g_brk_break(brk, 0); return; }
    fresh = *(const int32_t *)((uint8_t *)brk + SH_AI_BRK_BROKEN) == -1;
    /* every piece the breakable has, however many (where each sat before the break) */
    if (fresh) {
        lpos = (float (*)[3])malloc(sizeof *lpos * (size_t)n);
        lax = (float (*)[9])malloc(sizeof *lax * (size_t)n);
        if (!lpos || !lax) fresh = 0;   /* without memory the pieces stay where the break put them */
    }
    for (i = 0; i < n && fresh; i++) {
        if (!bodies[i]) continue;
        memcpy(lpos[i], bodies[i] + SH_AI_RB_POS, sizeof lpos[i]);
        memcpy(lax[i], bodies[i] + SH_AI_RB_AXIS, sizeof lax[i]);
    }
    g_brk_break(brk, 0);
    if (!dd_phys_vec(brk, SH_AI_VSLOT_ORIGIN, org, 3) || !dd_phys_vec(brk, SH_AI_VSLOT_AXIS, ax, 9)) {
        free(lpos);
        free(lax);
        return;
    }
    if (!owner || !dd_phys_vec(owner, SH_AI_VSLOT_ORIGIN, oorg, 3)) memcpy(oorg, org, sizeof oorg);
    if (hit && !add) hit = NULL;
    if (hit) { memcpy(ext, hit, sizeof ext); sh_ai_dd_unit(ext); if (sh_ai_dd_len(ext) <= 0.0f) { ext[0] = 0; ext[1] = 0; ext[2] = 1; } }
    for (i = 0; i < n; i++) {
        uint8_t *b = bodies[i], *props;
        float lin[3], ang[3], *p, *o, w[3], lb[3], j[9], inv[9], det, im;
        int r, c;
        if (!b) continue;
        p = (float *)(b + SH_AI_RB_POS);
        o = (float *)(b + SH_AI_RB_AXIS);
        props = *(uint8_t **)(b + SH_AI_RB_PROPS);
        if (fresh) {                       /* where the model places the piece: local x axis + origin, local axis x axis */
            float q[9];
            for (c = 0; c < 3; c++) p[c] = org[c] + lpos[i][0] * ax[c] + lpos[i][1] * ax[3 + c] + lpos[i][2] * ax[6 + c];
            for (r = 0; r < 3; r++) for (c = 0; c < 3; c++)
                q[3 * r + c] = lax[i][3 * r] * ax[c] + lax[i][3 * r + 1] * ax[3 + c] + lax[i][3 * r + 2] * ax[6 + c];
            memcpy(o, q, sizeof q);
            if (props && g_fxphys_place)
                g_fxphys_place(*(void **)(props + SH_AI_PROPS_BROADPHASE), b + SH_AI_RB_SPOBJECT, p, o, NULL);
        }
        if (i >= spec->n || !props) continue;
        sh_ai_destruct_velocity(&spec->piece[i], oorg, ax, ext, p, spec->max_speed, spec->max_spin, dd_rand, NULL,
                                lin, ang);
        im = *(const float *)(props + SH_AI_PROPS_INV_MASS);
        memcpy(j, props + SH_AI_PROPS_INV_INERTIA, sizeof j);
        det = j[0] * (j[4] * j[8] - j[5] * j[7]) - j[1] * (j[3] * j[8] - j[5] * j[6]) + j[2] * (j[3] * j[7] - j[4] * j[6]);
        if (im <= 0.0f || det == 0.0f || det != det) continue;
        inv[0] = (j[4] * j[8] - j[5] * j[7]) / det; inv[1] = (j[2] * j[7] - j[1] * j[8]) / det;
        inv[2] = (j[1] * j[5] - j[2] * j[4]) / det; inv[3] = (j[5] * j[6] - j[3] * j[8]) / det;
        inv[4] = (j[0] * j[8] - j[2] * j[6]) / det; inv[5] = (j[2] * j[3] - j[0] * j[5]) / det;
        inv[6] = (j[3] * j[7] - j[4] * j[6]) / det; inv[7] = (j[1] * j[6] - j[0] * j[7]) / det;
        inv[8] = (j[0] * j[4] - j[1] * j[3]) / det;
        for (r = 0; r < 3; r++) w[r] = o[3 * r] * ang[0] + o[3 * r + 1] * ang[1] + o[3 * r + 2] * ang[2];   /* O w */
        for (r = 0; r < 3; r++) lb[r] = inv[3 * r] * w[0] + inv[3 * r + 1] * w[1] + inv[3 * r + 2] * w[2];  /* I (O w) */
        {
            float *lm = (float *)(b + SH_AI_RB_LINEAR), *am = (float *)(b + SH_AI_RB_ANGULAR);
            for (c = 0; c < 3; c++) {
                float lw = lb[0] * o[c] + lb[1] * o[3 + c] + lb[2] * o[6 + c];                               /* O^T */
                lm[c] = (add ? lm[c] : 0.0f) + lin[c] / im;
                am[c] = (add ? am[c] : 0.0f) + lw;
            }
        }
        b[SH_AI_RB_SETTLED] = 0;
        b[SH_AI_RB_ACTIVE] = 1;
    }
    free(lpos);
    free(lax);
}

static char brk_gore_detour(void *mgr, void *brk, const float *tag, const float *axis, const float *pos,
                            const float *dir, const float *falloff, void *gore_behavior)
{
    sh_ai_destruct_spec spec;
    const char *names[10];
    int n = 0, have = 0;
    char r = 0;
    __try {
        n = sh_companions_def_chain(brk, names, 10);
        have = n > 0 && sh_ai_destructible_find(names, n, &spec);
    } __except (sh_ai_av_only(GetExceptionCode())) { have = 0; }
    if (!have) return g_brkg_orig(mgr, brk, tag, axis, pos, dir, falloff, gore_behavior);
    /* a decl that ignores the external force takes nothing of the hit: neither the damage's weapon-specific gore
     * nor the hit's explosion record the spawn queues when this answers true */
    if (!spec.ignore_external) r = g_brkg_orig(mgr, brk, tag, axis, pos, dir, falloff, gore_behavior);
    __try { destruct_activate(brk, &spec, t_wound_owner, dir, !spec.ignore_external); }
    __except (sh_ai_av_only(GetExceptionCode())) { }
    return r;
}

static int e_destructible(void)
{
    if (!g_brk_break || !g_fxphys_place) return -1;
    /* the owner the pieces are thrown in the frame of comes from ShowWound; without it their own origin serves */
    if (g_wound_target)
        (void)commit_hook((void *)g_wound_target, (void *)show_wound_detour, k_ai_wound_prologue, SH_AI_WOUND_STOLEN,
                          (void **)&g_wound_orig, &g_wound_failed, "destructible");
    return commit_hook((void *)g_brkg_target, (void *)brk_gore_detour, k_ai_brk_gore_prologue, SH_AI_BRK_GORE_STOLEN,
                       (void **)&g_brkg_orig, &g_brkg_failed, "destructible") ? 1 : -1;
}

/* ---- wound damage counts (script_api_ai.h, "Wound damage counts") */

typedef uint8_t (*ai_daw_fn)(void *gore, void *wound, void *record, void *group_decl, int group, int lost,
                             float max_health);
static ai_daw_fn g_daw_target, g_daw_orig;
static int g_daw_failed;
static volatile LONG g_daw_any;   /* a demon asked: until then the detour only calls through */

static uint8_t daw_detour(void *gore, void *wound, void *record, void *group_decl, int group, int lost,
                          float max_health)
{
    void *owner = NULL;
    uint32_t id, mark = 0;
    float total = 0.0f, relative = 0.0f, damage = 0.0f;
    int st, ok = 0;
    uint8_t pass;
    if (!g_daw_any || !gore || !wound || !record)
        return g_daw_orig(gore, wound, record, group_decl, group, lost, max_health);
    __try { owner = *(void * const *)((const uint8_t *)gore + SH_AI_GORE_OWNER); }
    __except (sh_ai_av_only(GetExceptionCode())) { owner = NULL; }
    id = owner ? spawn_id_of(owner) : SH_SCRIPT_SPAWN_ID_NONE;
    if (!owner || !sh_wound_count_on(owner, id))
        return g_daw_orig(gore, wound, record, group_decl, group, lost, max_health);
    __try {
        total = *(const float *)((const uint8_t *)wound + SH_AI_WOUND_TOTAL_REQUIRED);
        relative = *(const float *)((const uint8_t *)wound + SH_AI_WOUND_RELATIVE_REQUIRED);
        damage = *(const float *)((const uint8_t *)record + SH_AI_GFD_DAMAGE);
        mark = sh_wound_count_mark(record);
        ok = 1;
    } __except (sh_ai_av_only(GetExceptionCode())) { ok = 0; }
    if (!ok) return g_daw_orig(gore, wound, record, group_decl, group, lost, max_health);
    /* every gate but the group's loss, as the game runs them (the loss is read once, only for that gate) */
    pass = g_daw_orig(gore, wound, record, group_decl, group, SH_AI_DAW_LOST_RAISED, max_health);
    st = sh_wound_count_hit(owner, id, wound, record, mark, sh_wound_count_threshold(total, relative, max_health),
                            damage, pass != 0);
    if (st < 0) return g_daw_orig(gore, wound, record, group_decl, group, lost, max_health);
    return (uint8_t)st;
}

static int e_wound_damage_counts(void *ai, int on)
{
    uint32_t id = spawn_id_of(ai);
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return -1;
    if (!on) {
        (void)sh_wound_count_set(ai, id, 0);
        return 1;
    }
    if (!commit_hook((void *)g_daw_target, (void *)daw_detour, k_ai_daw_prologue, SH_AI_DAW_STOLEN,
                     (void **)&g_daw_orig, &g_daw_failed, "wound_damage_counts"))
        return -1;
    if (!sh_wound_count_set(ai, id, 1)) return 0;
    if (!InterlockedExchange(&g_daw_any, 1))
        ai_log("Mod scripts: a demon's gore wounds now open on the damage inside each wound's own spheres "
               "(wound_damage_counts).");
    return 1;
}

/* ---- the compositions */

static const sh_script_ai_engine k_engine;

/* Path-cache keys of the compositions: 64 per demon (animation_fits +0, firing_position +32). */
static int ai_key(void *ai)
{
    return 0x40000000 | (int)((((uintptr_t)ai >> 4) & 0x3FF) << 15);   /* 2 * SH_AI_KEY_SPAN keys a demon */
}

static int e_anim_valid(void *ai, const char *node, unsigned tests, int side, unsigned seed, int *index)
{
    return sh_ai_anim_valid_run(&k_engine, ai, node, tests, side, seed, ai_key(ai), index);
}

static int e_firing_position(void *ai, const sh_ai_position_query *q, float out[3])
{
    return sh_ai_firing_run(&k_engine, ai, q, ai_key(ai) + SH_AI_KEY_SPAN, out);
}

static int e_spline_clear(void *ai, const sh_ai_spline_query *q, float (*out)[3], int cap, int *n)
{
    return sh_ai_spline_run(&k_engine, ai, q, out, cap, n);
}

static int e_flies(void *ai)
{
    const sh_rf_host *h = sh_script_reflect_host();
    sh_rf_loc loc = {0};
    long long air;
    int value, flies = 0;
    char why[128];
    if (h && h->read && h->enum_value &&
        sh_rf_resolve(h, ai, "idAI2", "aiConstants.movement.defaultMovementMode", &loc, why, sizeof why)) {
        flies = loc.kind == SH_RF_ENUM && loc.size == sizeof value &&
                h->enum_value(h->ctx, loc.type, "AIMOVEMODE_AIR", &air) &&
                h->read(h->ctx, loc.addr, &value, sizeof value) && value == air;
        sh_rf_loc_free(&loc);
    }
    return flies;
}

typedef struct {
    const sh_rf_host *host;
    uint32_t slot, owner;
} ai_component_slot;

static void *ai_component(void *ai, const char *name, ai_component_slot *cached)
{
    const sh_rf_host *h = sh_script_reflect_host();
    void *component, *owner;
    if (!ai || !h || !h->read || !h->enum_value) return NULL;
    if (cached->host != h) {
        sh_rf_field array, owner_field;
        long long slot;
        if (!h->enum_value(h->ctx, "aiComponentId_t", name, &slot) ||
            !sh_rf_find_field(h, "idAI2", "aiComponents", &array) ||
            slot < 0 || (uint64_t)slot >= array.size / sizeof component ||
            !sh_rf_find_field(h, "idAI2Component", "owner", &owner_field) || owner_field.size != sizeof ai) return NULL;
        cached->slot = array.offset + (uint32_t)slot * (uint32_t)sizeof component;
        cached->owner = owner_field.offset;
        cached->host = h;
    }
    if (!h->read(h->ctx, (char *)ai + cached->slot, &component, sizeof component) || !component ||
        !h->read(h->ctx, (char *)component + cached->owner, &owner, sizeof owner) || owner != ai) return NULL;
    return component;
}

typedef struct {
    const sh_rf_host *host;
    uint32_t enabled, traversal;
} ai_flight_fields;

static void *flight_controller(void *ai, ai_flight_fields **fields)
{
    static ai_component_slot slot;
    static ai_flight_fields cached;
    const sh_rf_host *h = sh_script_reflect_host();
    void *flight = ai_component(ai, "AICOMPONENT_FLIGHT", &slot);
    if (!flight) return NULL;
    if (cached.host != h) {
        sh_rf_field enabled, traversal;
        if (!sh_rf_find_field(h, "idAI2Component_Flight", "enabled", &enabled) || enabled.size != 1 ||
            !sh_rf_find_field(h, "idAI2Component_Flight", "currentTraversalIndex", &traversal) ||
            traversal.size != sizeof(int)) return NULL;
        cached.enabled = enabled.offset;
        cached.traversal = traversal.offset;
        cached.host = h;
    }
    *fields = &cached;
    return flight;
}

static int e_flight_enabled(void *ai, int set)
{
    ai_flight_fields *f;
    unsigned char enabled;
    char *flight = flight_controller(ai, &f);
    if (!flight) return -1;
    __try {
        if (set >= 0) flight[f->enabled] = (char)(set != 0);
        enabled = (unsigned char)flight[f->enabled];
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
    return enabled != 0;
}

static int e_flight_traversal(void *ai)
{
    ai_flight_fields *f;
    int index;
    char *flight = flight_controller(ai, &f);
    if (!flight || !f->host->read(f->host->ctx, flight + f->traversal, &index, sizeof index)) return -1;
    return index >= 0;
}

static int e_flight_bank(void *ai, float *bank)
{
    typedef void *(*params_fn)(void *);
    static const sh_rf_host *cached_host;
    static sh_rf_field roll, maximum;
    ai_flight_fields *fields;
    char *flight = flight_controller(ai, &fields), *params;
    uint32_t rva = SH_RVA(0x3D5E90u, 0x3D53A0u);
    float angle, limit;
    if (!flight || !g_base || !rva) return 0;
    if (cached_host != fields->host) {
        if (!sh_rf_find_field(fields->host, "idAI2Component_Flight", "currentRoll", &roll) ||
            !sh_rf_find_field(fields->host, "idDeclAIComponent_Flight::flightParams_t", "maxRollAngle", &maximum) ||
            roll.size != sizeof angle || maximum.size != sizeof limit) return 0;
        cached_host = fields->host;
    }
    /* The controller's own selector chooses ordinary or fast flight parameters. */
    __try { params = ((params_fn)(g_base + rva))(ai); }
    __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    if (!params || !cached_host->read(cached_host->ctx, flight + roll.offset, &angle, sizeof angle) ||
        !cached_host->read(cached_host->ctx, params + maximum.offset, &limit, sizeof limit) ||
        !isfinite(angle) || !isfinite(limit) || limit < 0.0f) return 0;
    *bank = limit > 0.0f ? angle / limit : 0.0f;
    return isfinite(*bank);
}

static int e_level_flight(void *ai)
{
    ai_flight_fields *fields;
    void *flight = flight_controller(ai, &fields);
    uint32_t rva = SH_RVA(0x547E50u, 0x5471D0u);
    if (!flight || !g_base || !rva) return 0;
    __try {
        ((void (*)(void *))(g_base + rva))(flight);
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static int e_charge_destination(void *ai, float out[3])
{
    static ai_component_slot slot;
    static const sh_rf_host *cached_host;
    static sh_rf_field open, destination, definition, offset;
    const sh_rf_host *h = sh_script_reflect_host();
    void *decl = NULL;
    float adjustment[3];
    unsigned char ready;
    char *soul = ai_component(ai, "AICOMPONENT_LOSTSOUL", &slot);
    if (!soul) return 0;
    if (cached_host != h) {
        if (!sh_rf_find_field(h, "idAI2Component_LostSoul", "chargePathOpen", &open) || open.size != 1 ||
            !sh_rf_find_field(h, "idAI2Component_LostSoul", "chargeDestination", &destination) || destination.size != sizeof adjustment ||
            !sh_rf_find_field(h, "idAI2Component", "componentDecl", &definition) || definition.size != sizeof decl ||
            !sh_rf_find_field(h, "idDeclAIComponent_LostSoul", "chargeDestinationOffset", &offset) || offset.size != sizeof adjustment) return 0;
        cached_host = h;
    }
    if (!h->read(h->ctx, soul + open.offset, &ready, sizeof ready) || !ready ||
        !h->read(h->ctx, soul + destination.offset, out, sizeof adjustment) ||
        !h->read(h->ctx, soul + definition.offset, &decl, sizeof decl) || !decl ||
        !h->read(h->ctx, (char *)decl + offset.offset, adjustment, sizeof adjustment)) return 0;
    for (int i = 0; i < 3; ++i) out[i] += adjustment[i];
    return 1;
}

static int e_flight_traversals_ahead(void *ai)
{
    typedef struct { void *data; int count, capacity; uint64_t flags; } flight_list;
    typedef struct { void *vtable; flight_list times, values; } flight_curve;
    typedef struct { flight_list smoothed, raw; flight_curve curve; } flight_path;
    typedef float *(*nearest_fn)(void *, float *, const float *);
    typedef int (*index_fn)(void *, float);
    uint32_t nearest = SH_RVA(0x5CE0A0u, 0x5CD2F0u);
    uint32_t index = SH_RVA(0x425900u, 0x4249C0u);
    ai_flight_fields *fields;
    uint8_t *flight = flight_controller(ai, &fields);
    if (!flight || !g_base || !nearest || !index) return -1;
    __try {
        /* Both flight controllers locate newOrigin on flightPath's smoothed curve. */
        flight_path *path = (flight_path *)(flight + 0x18);
        const sh_ai_flight_node *nodes = path->smoothed.data;
        int count = path->smoothed.count, next;
        float time;
        if (!count) return 0;
        if (!nodes || count < 0 || count > path->smoothed.capacity) return -1;
        if (!sh_ai_route_has_traversal(nodes, count, 0)) return 0;
        if (count == 1) return 1;
        if (path->curve.times.count != count || path->curve.values.count != count ||
            !path->curve.times.data || !path->curve.values.data) return -1;
        ((nearest_fn)(g_base + nearest))(path, &time, (const float *)(flight + 0xE4));
        next = ((index_fn)(g_base + index))(&path->curve, time);
        return sh_ai_route_has_traversal(nodes, count, next);
    } __except (sh_ai_av_only(GetExceptionCode())) { return -1; }
}

static int e_configure_charge(void *ai, const float values[8])
{
    typedef const uint8_t *(*find_fn)(void *, const char *);
    const char *cls = "idLostSoulCombat_ChargeAttackMoveV2";
    const sh_rf_host *h = sh_script_reflect_host();
    const uint8_t *alert = alert_fsm_of(ai);
    sh_rf_field manager, fields[8];
    sh_ai_path_fields path = {0};
    if (!h || !alert || !fsm_rf_ready() ||
        !sh_rf_find_field(h, "idFiniteStateMachine", "manager", &manager) || manager.size != sizeof(void *)) return 0;
    for (int i = 0; i < 8; ++i)
        if (!sh_rf_find_field(h, cls, sh_ai_charge_fields[i], &fields[i]) || fields[i].size != sizeof(float)) return 0;
    path.data = g_fsm_o_data;
    path.name = g_fsm_o_state;
    __try {
        void *owner = *(void *const *)(alert + manager.offset);
        find_fn find = (find_fn)sh_ai_vfn(owner, SH_AI_FSM_FIND_CHILD_SLOT);
        const uint8_t *graph = find ? find(owner, "lostsoul_combatcharge") : NULL;
        if (!graph || *(void *const *)(graph + manager.offset) != owner) return 0;
        uint8_t *state = (uint8_t *)sh_ai_named_fsm_state(graph, "lsCombatCharge_Move", &path);
        if (!sh_ai_state_is(state, cls)) return 0;
        /* These belong to this actor's state. Its shared transition data and active motion stay intact. */
        for (int i = 0; i < 8; ++i)
            memcpy(state + fields[i].offset, &values[i], sizeof(float));
    }
    __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static int e_detonate(void *ai)
{
    static ai_component_slot slot;
    uint32_t rva = SH_RVA(0x556EC0u, 0x555F50u);
    const sh_rf_host *h = sh_script_reflect_host();
    uint8_t *soul = ai_component(ai, "AICOMPONENT_LOSTSOUL", &slot);
    static const sh_rf_host *cached;
    static sh_rf_field definition, suicide;
    void *decl, *damage;
    if (!soul || !g_base || !rva) return 0;
    if (cached != h) {
        if (!sh_rf_find_field(h, "idAI2Component", "componentDecl", &definition) ||
            !sh_rf_find_field(h, "idDeclAIComponent_LostSoul", "suicideDecl", &suicide) ||
            definition.size != sizeof decl || suicide.size != sizeof damage) return 0;
        cached = h;
    }
    if (!h->read(h->ctx, soul + definition.offset, &decl, sizeof decl) || !decl ||
        !h->read(h->ctx, (uint8_t *)decl + suicide.offset, &damage, sizeof damage) || !damage) return 0;
    /* This component handles deferred AI damage, death reactions and ownership. */
    __try { ((void (*)(void *))(g_base + rva))(soul); }
    __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static int e_flight_area(void *ai, const float pos[3], float out[3])
{
    typedef float *(*project_fn)(void *map, float out[3], uint32_t monster, const float pos[3], int id[2]);
    uint32_t rva = SH_RVA(0x5CDFE0u, 0x5CD230u);
    uint8_t *game = sh_entity_gamemgr();
    ai_flight_fields *fields;
    double monster;
    int id[2] = { -1, -1 };
    if (!game || !g_base || !rva || !flight_controller(ai, &fields) ||
        !e_event(ai, SH_AI_EV_GET_MONSTER_TYPE, NULL, 0, &monster)) return 0;
    __try {
        /* Shared_ShouldInvalidSuicide queries idAIManager::flightMap on both renderers. */
        uint8_t *map = game + 0x324C90;
        if (map[0x168])
            ((project_fn)(g_base + rva))(map, out, (uint32_t)(int32_t)monster, pos, id);
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return id[0] >= 0;
}

#include "script_flight_line.h"
typedef char sh_flight_map_layout_check[(sizeof(sh_flight_parent) == 0xa8 && sizeof(sh_flight_cell) == 0x78) ? 1 : -1];

static int e_flight_anim_line(void *ai, const float from[3], const float delta[3])
{
    const sh_script_engine *common = sh_script_api_engine();
    const uint8_t *game = sh_entity_gamemgr();
    ai_flight_fields *fields;
    float axis[9], to[3];
    double monster;
    if (!game || !flight_controller(ai, &fields) || !common || !common->body_axis ||
        !common->body_axis(ai, axis) || !e_event(ai, SH_AI_EV_GET_MONSTER_TYPE, NULL, 0, &monster)) return 0;
    for (int i = 0; i < 3; ++i)
        to[i] = from[i] + delta[0] * axis[i] + delta[1] * axis[3+i] + delta[2] * axis[6+i];
    __try {
        const uint8_t *map = game + 0x324C90;
        int count = *(const int *)(map + 8);
        return map[0x168] && count > 0 && count <= *(const int *)(map + 12) &&
               sh_flight_line(*(const sh_flight_parent *const *)map, count, (uint32_t)(int32_t)monster, from, to);
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
}

static const sh_script_ai_engine k_engine = {
    e_entity, e_handle_of, e_is_ai, e_origin, e_yaw, e_event, e_park, e_enemy, e_awareness,
    e_move_status, e_trigger_state, e_path, e_frame,
    e_eye, e_sight, e_ground, e_anim_delta,
    e_set_recoil, e_weapon_ready, e_aim_point, e_anim_valid, e_path_points, e_firing_position, e_spline_clear,
    e_pain_string, e_block_pain, e_weapon_hand, e_item,
    e_fire_modes, e_focus_state, e_muzzle_test, e_clear_move, e_idle_turn_entry,
    e_laser_add, e_laser_remove, e_rear_footsteps,
    e_step_state, e_step_interrupt, e_gore_init, e_wound_hides, e_held, e_posed_legs, e_fk_reference_pose,
    e_interrupt_blend, e_destructible, e_weapon_use, e_wound_damage_counts, e_snapmap_order,
    e_release, e_anim_variable, e_relations, e_off_limits, e_world_clear, e_world_ground, e_request_pain, e_wound_effect,
    e_body_status, e_reset_motion_correction, e_on_ground, e_replace_action_entity, e_flies,
    e_flight_enabled, e_flight_traversal, e_level_flight, e_flight_area, e_flight_traversals_ahead, e_charge_destination,
    e_configure_charge, e_detonate, e_flight_bank, e_flight_anim_line, e_wound_disables_hit_group, e_clear_enemy
};
/* The table the calls use: k_engine less the calls whose game parts this executable lacks (they then refuse). */
static sh_script_ai_engine g_live;


/* The AI signatures in enum sh_ai_sig order (src/sdk/sigs/ai.json and the tables it shares). */
static const sh_sig_id k_ai_sig[] = {
    SH_SIG_AiIsRunningScript, SH_SIG_AiGetAwareness, SH_SIG_AiEntityPtrGet,
    SH_SIG_AiPathSite, SH_SIG_AiRecoilPlay, SH_SIG_AiNextPull,
    SH_SIG_AiAimFocusSite, SH_SIG_AiPainStringSite, SH_SIG_AiThreatRow,
    SH_SIG_AiPathLength, SH_SIG_AiAnimOfProp, SH_SIG_AiAnimDelta,
    SH_SIG_AiWeaponInSlot, SH_SIG_InventoryGetItem, SH_SIG_AiMoveTransition,
    SH_SIG_AiMuzzleTest, SH_SIG_AiClearMove, SH_SIG_AiFireThink,
    SH_SIG_AiIdleAction, SH_SIG_AiCheckPull, SH_SIG_AiLaserAdd,
    SH_SIG_AiLaserRemove, SH_SIG_AiLaserState, SH_SIG_AiFootTable,
    SH_SIG_AiCmdSetWait, SH_SIG_AiMoveStage, SH_SIG_AiGoreInitSite,
    SH_SIG_AiShowWound, SH_SIG_AiMeshHideSite, SH_SIG_AiPainStart,
    SH_SIG_AiRigEntry, SH_SIG_AiRigRun, SH_SIG_AiRigBlock,
    SH_SIG_AiRigEval, SH_SIG_AiRigSolve, SH_SIG_AiRigSite,
    SH_SIG_AiFkReference, SH_SIG_AiWebLeaf, SH_SIG_AiWebForceState,
    SH_SIG_AiWebUpdate, SH_SIG_AiBreakableGore, SH_SIG_AiBreakableBreak,
    SH_SIG_AiFxPhysPlace, SH_SIG_AiWeaponUse, SH_SIG_AiDamageWound,
    SH_SIG_AiWebScalarSet, SH_SIG_AiUpdateRelations, SH_SIG_AiBestRelation,
    SH_SIG_AiFsmMove, SH_SIG_AiGameTime, SH_SIG_AiResetMotionCorrection,
    SH_SIG_AnimatedSphereContact, SH_SIG_AiPainGroupIndex
};
typedef char k_ai_sig_matches_enum[sizeof k_ai_sig / sizeof k_ai_sig[0] == SH_AI_SIG_COUNT ? 1 : -1];

int sh_script_ai_install(const uint8_t *module_base)
{
    sig_result r[SH_AI_SIG_COUNT];
    const uint8_t *site;
    int i;
    sh_script_ai_register();
    sh_ai_nav_register();
    sh_ai_perception_register(module_base);
    sh_ai_bot_register(module_base);
    if (!module_base) return 0;
    g_base = (uint8_t *)module_base;
    for (i = 0; i <= SH_AI_SIG_PATH_SITE; i++) {
        if (sh_sig_resolve_id(module_base, k_ai_sig[i], &r[i]) != SIG_OK) {
            ai_log("Mod scripts cannot drive demons in this session: the game function they need (%s) was not "
                   "found in this executable.", sh_sig_name(k_ai_sig[i]));
            return 0;
        }
    }
    g_irs_target = (ai_irs_fn)r[SH_AI_SIG_IS_RUNNING_SCRIPT].addr;
    g_get_awareness = (ai_awareness_fn)r[SH_AI_SIG_GET_AWARENESS].addr;
    g_ptr_get = (ai_ptr_get_fn)r[SH_AI_SIG_ENTITY_PTR_GET].addr;
    site = (const uint8_t *)r[SH_AI_SIG_PATH_SITE].addr;
    g_path_key = (ai_path_key_fn)(site + SH_AI_PATH_SITE_KEY_CALL + 5 + rel32_at(site + SH_AI_PATH_SITE_KEY_CALL + 1));
    g_path_global = (const uint64_t *)(site + SH_AI_PATH_SITE_GLOBAL_LOAD + 7 +
                                       rel32_at(site + SH_AI_PATH_SITE_GLOBAL_LOAD + 3));
    g_path_query = (ai_path_query_fn)(site + SH_AI_PATH_SITE_QUERY_CALL + 5 +
                                      rel32_at(site + SH_AI_PATH_SITE_QUERY_CALL + 1));
    g_ai2_type = AI_IDAI2_TYPEINFO_RVA ? module_base + AI_IDAI2_TYPEINFO_RVA : NULL;
    if (!g_ai2_type || !sh_script_api_engine()) {
        ai_log("Mod scripts cannot drive demons in this session: this is not the game build Snapmap+ supports.");
        return 0;
    }
    if (memcmp((const void *)g_irs_target, k_ai_irs_prologue, SH_AI_IRS_STOLEN) != 0) {
        ai_log("Mod scripts cannot drive demons in this session: the game's script-state function is not the "
               "expected one (another tool may have changed it).");
        return 0;
    }
    /* the remaining game functions: a missing one takes only its own call away */
    g_live = k_engine;
    for (i = SH_AI_SIG_PATH_SITE + 1; i < SH_AI_SIG_COUNT; i++) {
        if (sh_sig_resolve_id(module_base, k_ai_sig[i], &r[i]) != SIG_OK) {
            r[i].addr = 0;
            ai_log("Mod scripts: the game function %s was not found in this executable; the script call that needs "
                   "it is unavailable in this session.", sh_sig_name(k_ai_sig[i]));
        }
    }
    g_move_target = (ai_move_fn)r[SH_AI_SIG_MOVE_TRANSITION].addr;
    g_reset_motion_correction = (void (*)(void *))r[SH_AI_SIG_RESET_CORRECTION].addr;
    if (!g_reset_motion_correction) g_live.reset_motion_correction = NULL;
    if (r[SH_AI_SIG_RECOIL_PLAY].addr) g_recoil_site = (uint8_t *)r[SH_AI_SIG_RECOIL_PLAY].addr;
    else g_live.set_recoil = NULL;
    if (!r[SH_AI_SIG_WEAPON_USE].addr) g_live.weapon_use = NULL;   /* its offsets are the signature's own bytes */
    if ((site = (const uint8_t *)r[SH_AI_SIG_NEXT_PULL].addr) != NULL) {
        g_fire_decl = (ai_fire_decl_fn)(site + SH_AI_NEXT_PULL_DECL_CALL + 5 + rel32_at(site + SH_AI_NEXT_PULL_DECL_CALL + 1));
        g_slot_table = (const int32_t *)(site + SH_AI_NEXT_PULL_SLOT_TABLE + 7 +
                                         rel32_at(site + SH_AI_NEXT_PULL_SLOT_TABLE + 3));
    } else g_live.weapon_ready = NULL;
    if ((site = (const uint8_t *)r[SH_AI_SIG_AIM_FOCUS_SITE].addr) != NULL)
        g_focus = (ai_focus_fn)(site + SH_AI_AIM_FOCUS_CALL + 5 + rel32_at(site + SH_AI_AIM_FOCUS_CALL + 1));
    else g_live.aim_point = NULL;
    if ((site = (const uint8_t *)r[SH_AI_SIG_PAIN_STRING_SITE].addr) != NULL) {
        g_intern = (ai_intern_fn)(site + SH_AI_PAIN_INTERN_CALL + 5 + rel32_at(site + SH_AI_PAIN_INTERN_CALL + 1));
        g_pain_site = (uint8_t *)site + SH_AI_PAIN_STUB_AT;
    } else g_live.pain_string = NULL;
    if (r[SH_AI_SIG_THREAT_ROW].addr) g_threat_target = (ai_threat_row_fn)r[SH_AI_SIG_THREAT_ROW].addr;
    else g_live.block_pain = NULL;
    if (r[SH_AI_SIG_PATH_LENGTH].addr) g_plen_target = (ai_path_length_fn)r[SH_AI_SIG_PATH_LENGTH].addr;
    else g_live.path_points = NULL;
    if (r[SH_AI_SIG_ANIM_OF_PROP].addr && r[SH_AI_SIG_ANIM_DELTA].addr) {
        g_anim_of_prop = (ai_anim_of_prop_fn)r[SH_AI_SIG_ANIM_OF_PROP].addr;
        g_anim_delta = (ai_anim_delta_fn)r[SH_AI_SIG_ANIM_DELTA].addr;
    } else {
        g_live.anim_delta = NULL;
        g_live.anim_valid = NULL;
    }
    /* Without the hand read the weapon calls have no weapon to read. */
    if (r[SH_AI_SIG_WEAPON_IN_SLOT].addr) g_weapon_in_slot = (void *(*)(void *, int))r[SH_AI_SIG_WEAPON_IN_SLOT].addr;
    else { g_live.trigger_state = NULL; g_live.weapon_ready = NULL; }
    if (r[SH_AI_SIG_INVENTORY_ITEM].addr) g_inventory_item = (void *(*)(void *, int))r[SH_AI_SIG_INVENTORY_ITEM].addr;
    else g_live.item = NULL;
    /* the fire calls read engine memory at offsets their signatures contain */
    if (!r[SH_AI_SIG_FIRE_THINK].addr) g_live.fire_modes = NULL;
    if (!r[SH_AI_SIG_MUZZLE_TEST].addr || !r[SH_AI_SIG_CHECK_PULL].addr) g_live.focus_state = NULL;
    if (r[SH_AI_SIG_MUZZLE_TEST].addr) g_muzzle = (uint64_t (*)(void *, int, void *))r[SH_AI_SIG_MUZZLE_TEST].addr;
    else g_live.muzzle_test = NULL;
    if (r[SH_AI_SIG_CLEAR_MOVE].addr) g_clear_move = (void (*)(void *, int))r[SH_AI_SIG_CLEAR_MOVE].addr;
    else g_live.clear_move = NULL;
    if (!r[SH_AI_SIG_IDLE_ACTION].addr) g_live.idle_turn_entry = NULL;
    /* the lasers: add and remove, the component's place in an idAI2 (in the ae_setLaserState handler), two reads
     * of the add that prove where the ribbon decl sits, and the engine's atom call (the pain site) */
    site = (const uint8_t *)r[SH_AI_SIG_LASER_ADD].addr;
    if (site && r[SH_AI_SIG_LASER_REMOVE].addr && r[SH_AI_SIG_LASER_STATE].addr && r[SH_AI_SIG_PAIN_STRING_SITE].addr &&
        !memcmp(site + SH_AI_LASER_ADD_DECL_AT, k_ai_laser_decl_read, sizeof k_ai_laser_decl_read) &&
        !memcmp(site + SH_AI_LASER_ADD_RIBBON_AT, k_ai_laser_ribbon_read, sizeof k_ai_laser_ribbon_read)) {
        g_laser_add = (ai_laser_fn)site;
        g_laser_remove = (ai_laser_fn)r[SH_AI_SIG_LASER_REMOVE].addr;
    } else {
        g_live.laser_add = NULL;
        g_live.laser_remove = NULL;
    }
    if (r[SH_AI_SIG_FOOT_TABLE].addr) g_foot_target = (ai_foot_table_fn)r[SH_AI_SIG_FOOT_TABLE].addr;
    else g_live.rear_footsteps = NULL;
    /* The pain start holds the alert cycle's request and the pain code calls; without it a parked demon takes no
     * pain and dies with no death clip. */
    if ((site = (const uint8_t *)r[SH_AI_SIG_PAIN_START].addr) != NULL &&
        site[SH_AI_PAIN_START_FSM_CALL] == 0xE8 && site[SH_AI_PAIN_START_CODE_CALL] == 0xE8) {
        g_fsm_request_target = (ai_fsm_request_fn)(site + SH_AI_PAIN_START_FSM_CALL + 5 +
                                                   rel32_at(site + SH_AI_PAIN_START_FSM_CALL + 1));
        g_pain_code = (ai_pain_code_fn)(site + SH_AI_PAIN_START_CODE_CALL + 5 +
                                        rel32_at(site + SH_AI_PAIN_START_CODE_CALL + 1));
        sh_script_api_on_frame(pain_take_step);
        ps_resolve(site);
    } else ai_log("Mod scripts: a demon a script drives will play no pain reaction or death clip in this session.");
    g_pain_group_index = (ps_group_index_fn)r[SH_AI_SIG_PAIN_GROUP_INDEX].addr;
    if (!g_ps.check) g_live.request_pain = NULL;
    /* the step calls read the stage where the move update does and end a command with the context's call;
     * without either, an order is given as it comes */
    if (r[SH_AI_SIG_CMD_SET_WAIT].addr && r[SH_AI_SIG_MOVE_STAGE].addr && r[SH_AI_SIG_IDLE_ACTION].addr)
        g_cmd_set_wait = (void (*)(void *, void *))r[SH_AI_SIG_CMD_SET_WAIT].addr;
    else {
        g_live.step_state = NULL;
        g_live.step_interrupt = NULL;
    }
    if ((site = (const uint8_t *)r[SH_AI_SIG_GORE_INIT_SITE].addr) != NULL) {
        g_gore_cvar = (const int32_t *)(site + SH_AI_GORE_SITE_CVAR + 7 + rel32_at(site + SH_AI_GORE_SITE_CVAR + 2));
        g_gore_damage = (uint32_t)rel32_at(site + SH_AI_GORE_SITE_DAMAGE + 3);
        g_gore_comp = (uint32_t)rel32_at(site + SH_AI_GORE_SITE_COMP + 3);
        g_gore_init = (ai_gore_init_fn)(site + SH_AI_GORE_SITE_CALL + 5 + rel32_at(site + SH_AI_GORE_SITE_CALL + 1));
    } else g_live.gore_init = NULL;
    g_wound_target = (ai_show_wound_fn)r[SH_AI_SIG_SHOW_WOUND].addr;
    g_sphere_target = (sphere_contact_fn)r[SH_AI_SIG_SPHERE_CONTACT].addr;
    if (!g_wound_target || !g_sphere_target) g_live.wound_disables_hit_group = NULL;
    sh_script_set_wound_observer(g_wound_target ? enable_wound_observer : NULL);
    if (!g_wound_target) g_live.wound_effect = NULL;
    if (g_wound_target && (site = (const uint8_t *)r[SH_AI_SIG_MESH_HIDE_SITE].addr) != NULL) {
        g_mesh_index = (ai_mesh_index_fn)(site + SH_AI_MESH_SITE_INDEX + 5 + rel32_at(site + SH_AI_MESH_SITE_INDEX + 1));
        g_mesh_hide = (ai_mesh_hide_fn)(site + SH_AI_MESH_SITE_HIDE + 5 + rel32_at(site + SH_AI_MESH_SITE_HIDE + 1));
    } else g_live.wound_hides = NULL;
    /* posed legs: the rig's entry, the two-bone component's evaluate (its address names the component, its call
     * the solve) and the demon's way to its rig runtime (the setup site's two displacements) */
    site = (const uint8_t *)r[SH_AI_SIG_RIG_SITE].addr;
    if (r[SH_AI_SIG_RIG_ENTRY].addr && r[SH_AI_SIG_RIG_RUN].addr && r[SH_AI_SIG_RIG_BLOCK].addr &&
        r[SH_AI_SIG_RIG_EVAL].addr && r[SH_AI_SIG_RIG_SOLVE].addr && site &&
        ((const uint8_t *)r[SH_AI_SIG_RIG_EVAL].addr)[SH_AI_RIG_EVAL_SOLVE_CALL] == 0xE8 &&
        (const uint8_t *)r[SH_AI_SIG_RIG_EVAL].addr + SH_AI_RIG_EVAL_SOLVE_CALL + 5 +
            rel32_at((const uint8_t *)r[SH_AI_SIG_RIG_EVAL].addr + SH_AI_RIG_EVAL_SOLVE_CALL + 1) ==
            (const uint8_t *)r[SH_AI_SIG_RIG_SOLVE].addr) {
        g_rig_target = (ai_rig_entry_fn)r[SH_AI_SIG_RIG_ENTRY].addr;
        g_rig_eval = (const void *)r[SH_AI_SIG_RIG_EVAL].addr;
        g_rig_solve = (ai_rig_solve_fn)r[SH_AI_SIG_RIG_SOLVE].addr;
        g_rig_model_off = (uint32_t)rel32_at(site + SH_AI_RIG_SITE_MODEL);
        g_rig_anim_off = (uint32_t)rel32_at(site + SH_AI_RIG_SITE_ANIM);
    } else g_live.posed_legs = NULL;
    /* the fk reference pose and the web's current leaf it calls first (the call at +0xA7 must reach that leaf) */
    site = (const uint8_t *)r[SH_AI_SIG_FK_REFERENCE].addr;
    if (site && r[SH_AI_SIG_WEB_LEAF].addr && site[SH_AI_FKREF_LEAF_CALL] == 0xE8 &&
        site + SH_AI_FKREF_LEAF_CALL + 5 + rel32_at(site + SH_AI_FKREF_LEAF_CALL + 1) ==
            (const uint8_t *)r[SH_AI_SIG_WEB_LEAF].addr) {
        g_fkref_target = (ai_fkref_fn)site;
        g_leaf_target = (ai_web_leaf_fn)r[SH_AI_SIG_WEB_LEAF].addr;
    } else g_live.fk_reference_pose = NULL;
    /* The interrupt mode: ForceState writes interruptBlend at web +0x570 and the update reads it there (both
     * found, the offsets the sigs test checks); the web is ai +0x222B8, the fk reference pose's check above. */
    if (!r[SH_AI_SIG_WEB_FORCE_STATE].addr || !r[SH_AI_SIG_WEB_UPDATE].addr || !g_live.fk_reference_pose)
        g_live.interrupt_blend = NULL;
    /* Destructibles: the weapon-specific gore of a gore breakable (detoured), the break and the broad phase move
     * (called; the sigs test checks the offsets each proves). */
    if (r[SH_AI_SIG_BREAKABLE_GORE].addr && r[SH_AI_SIG_BREAKABLE_BREAK].addr && r[SH_AI_SIG_FXPHYS_PLACE].addr) {
        g_brkg_target = (ai_brk_gore_fn)r[SH_AI_SIG_BREAKABLE_GORE].addr;
        g_brk_break = (ai_brk_break_fn)r[SH_AI_SIG_BREAKABLE_BREAK].addr;
        g_fxphys_place = (ai_fxphys_place_fn)r[SH_AI_SIG_FXPHYS_PLACE].addr;
    } else g_live.destructible = NULL;
    /* Wound damage counts: DamageActivatesWound (detoured at the first call; its window and the offsets the
     * detour reads are the sigs test's) */
    if (r[SH_AI_SIG_DAMAGE_WOUND].addr) g_daw_target = (ai_daw_fn)r[SH_AI_SIG_DAMAGE_WOUND].addr;
    else g_live.wound_damage_counts = NULL;
    /* the anim web's set-by-name (its offsets are the signature's own bytes) and the engine's atom call (the pain
     * site), which makes the name the web's rows compare */
    if (r[SH_AI_SIG_WEB_SCALAR_SET].addr && g_intern)
        g_web_scalar_set = (ai_web_scalar_set_fn)r[SH_AI_SIG_WEB_SCALAR_SET].addr;
    else g_live.anim_variable = NULL;
    /* The relations: the senses' table, whose layout the two functions show (the sigs test checks them). */
    if (!r[SH_AI_SIG_UPDATE_RELATIONS].addr || !r[SH_AI_SIG_BEST_RELATION].addr) g_live.relations = NULL;
    if (r[SH_AI_SIG_FSM_MOVE].addr) {
        /* idTransitionCode's vtable: lea rcx,[rip+disp] in the entrance move */
        const uint8_t *m = (const uint8_t *)r[SH_AI_SIG_FSM_MOVE].addr;
        __try {
            if (!memcmp(m + SH_AI_FSM_MOVE_VT_LEA, "\x48\x8D\x0D", 3) &&
                !memcmp(m + SH_AI_FSM_MOVE_CODE_STORE, "\xC7\x44\x24\x78\x05\x00\x00\x00", 8) &&
                !memcmp(m + SH_AI_FSM_MOVE_TAKE_CALL, "\xFF\x90\xA8\x00\x00\x00", 6))
                g_fsm_code_vt = m + SH_AI_FSM_MOVE_VT_LEA + 7 + rel32_at(m + SH_AI_FSM_MOVE_VT_LEA + 3);
        } __except (sh_ai_av_only(GetExceptionCode())) { g_fsm_code_vt = NULL; }
    }
    g_game_time = (ai_game_time_fn)r[SH_AI_SIG_GAME_TIME].addr;
    sh_script_ai_set_engine(&g_live);
    backend_log("SCRIPTS: AI calls resolved; the demon park hook is installed at the first command");
    return 1;
}

#else
typedef int sh_ai_hooks_pure_tu_placeholder;
#endif /* SH_SCRIPT_PURE */
