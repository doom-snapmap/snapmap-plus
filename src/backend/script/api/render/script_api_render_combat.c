/* script_api_render_combat.c -- see script_api_combat.h. The pure part (the calls, their argument checks and ownership,
 * the hooks' records) builds alone with SH_SCRIPT_PURE for the tests; the engine part fills the combat engine. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../../common/text.h"
#include "script_api_combat.h"
#include "../ai/script_summon.h"
#include "../../script_api_common.h"
#include "../../script_hooks.h"
#include "../ai/script_api_ai.h"   /* ai:fire parks the demon it fires from */

#define PI               3.14159265358979323846
#include "render_options.h"
#include "render_world.h"
#define REG_EFFECTS      "snapmap-plus.effects"

static sh_script_combat_engine g_ce;
static int g_have_ce;

void sh_script_combat_set_engine(const sh_script_combat_engine *engine)
{
    if (engine) { g_ce = *engine; g_have_ce = 1; }
    else { memset(&g_ce, 0, sizeof g_ce); g_have_ce = 0; }
}

#define CE(fn) (g_have_ce && g_ce.fn)

#define FX_HARD_MAX 64
static SRWLOCK g_fx_hard_lock = SRWLOCK_INIT;
static char   *g_fx_hard[FX_HARD_MAX];       /* whole names, or prefixes ending in '/' */
static volatile LONG g_fx_hard_n;

int sh_fx_hard_ends(int type, int screen_particle, int waiting)
{
    switch (type) {
    case SH_FX_TYPE_MODEL:
    case SH_FX_TYPE_RENDERPARM:
    case SH_FX_TYPE_BLUR_RADIAL:
    case SH_FX_TYPE_BLUR_GAUSSIAN:
    case SH_FX_TYPE_SCREEN_OVERLAY:
        return 1;
    case SH_FX_TYPE_PARTICLE:
        return screen_particle || waiting;
    case SH_FX_TYPE_LIGHT:
        return waiting != 0;
    default:
        return 0;
    }
}

int sh_fx_sound_held(int type, unsigned flags, int restart_before_end)
{
    const unsigned playing = SH_FX_ACTION_REQUESTED | SH_FX_ACTION_STARTED;
    return type == SH_FX_TYPE_SOUND && (flags & playing) == playing && !restart_before_end;
}

/* Both renderers lower the condition dispatch to eight arguments.
 * A tagged request resolves joints through ta even when the retired
 * tree still has a valid MD6 decl. Never start such an attachment. */
int sh_fx_request(sh_fx_request_fn request, void *mgr, int index, const float *origin, const float *axis,
                  int time, int tag, void *updater, unsigned char pure_origin)
{
    const uint8_t *m = mgr, *actions, *tree;
    if (!m || index < 0) return 0;
    actions = *(const uint8_t * const *)(m + SH_FX_MGR_ACTIONS);
    if (!actions || index >= *(const int *)(m + SH_FX_MGR_ACTIONS + 8)) return 0;
    if (*(const int *)(actions + (size_t)index * SH_FX_ACTION_SIZE + SH_FX_ACTION_TAG_COUNT) > 0) {
        tree = *(const uint8_t * const *)(m + SH_FX_MGR_ANIMATOR);
        if (tree && !*(const void * const *)(tree + SH_FX_ANIMATOR_JOINTS)) return 0;
    }
    request(mgr, index, origin, axis, time, tag, updater, pure_origin);
    return 1;
}

void *sh_fx_model_birth(const void *manager, int index, uint32_t previous_random)
{
    const uint8_t *mgr = (const uint8_t *)manager;
    const uint8_t *decl, *item, *actions, *clock;
    const char *name;
    if (!mgr || index < 0 || *(const uint32_t *)(mgr + SH_FX_MGR_RANDOM) == previous_random) return NULL;
    decl = *(const uint8_t * const *)(mgr + SH_FX_MGR_DECL);
    if (!decl || index >= *(const int *)(decl + SH_FX_DECL_COUNT)) return NULL;
    item = *(const uint8_t * const *)(decl + SH_FX_DECL_ITEMS);
    if (!item) return NULL;
    item += (size_t)index * SH_FX_ITEM_SIZE;
    if (*(const int *)(item + SH_FX_ITEM_TYPE) != SH_FX_TYPE_MODEL || !*(void * const *)(item + SH_FX_ITEM_CUSTOM_TABLE2)) return NULL;
    clock = *(const uint8_t * const *)(item + SH_FX_ITEM_CUSTOM_PARM);
    if (!clock || !(name = *(const char * const *)(clock + SH_COMBAT_DECL_NAME)) || _stricmp(name, "gpuparticletexanimparms0")) return NULL;
    name = *(const char * const *)(decl + SH_COMBAT_DECL_NAME);
    if (!name || _strnicmp(name, "mods/", 5)) return NULL;
    actions = *(const uint8_t * const *)(mgr + SH_FX_MGR_ACTIONS);
    return actions ? *(void * const *)(actions + (size_t)index * SH_FX_ACTION_SIZE + SH_FX_ACTION_MODEL) : NULL;
}

float sh_fx_model_seed(uint32_t random, uint32_t birth)
{
    uint32_t bits = random + birth * 0x9e3779b9u;
    bits ^= bits >> 16;
    bits *= 0x85ebca6bu;
    bits ^= bits >> 13;
    bits *= 0xc2b2ae35u;
    return (float)((bits ^ (bits >> 16)) >> 8) / 16777216.0f;
}

static int fx_hard_matches(const char *entry, const char *name)
{
    size_t n = strlen(entry);
    if (n && entry[n - 1] == '/') return _strnicmp(entry, name, n) == 0;
    return _stricmp(entry, name) == 0;
}

int sh_fx_hard_is(const char *decl_name)
{
    int i, n, is = 0;
    if (!g_fx_hard_n || !decl_name || !decl_name[0]) return 0;
    AcquireSRWLockShared(&g_fx_hard_lock);
    n = (int)g_fx_hard_n;
    for (i = 0; i < n && !is; i++) is = fx_hard_matches(g_fx_hard[i], decl_name);
    ReleaseSRWLockShared(&g_fx_hard_lock);
    return is;
}

int sh_fx_hard_add(const char *name)
{
    int i, n, ok = 0;
    char *copy;
    if (!name || !name[0]) return 0;
    AcquireSRWLockExclusive(&g_fx_hard_lock);
    n = (int)g_fx_hard_n;
    for (i = 0; i < n; i++)
        if (!_stricmp(g_fx_hard[i], name)) { ok = 1; break; }
    if (!ok && n < FX_HARD_MAX && (copy = _strdup(name)) != NULL) {
        g_fx_hard[n] = copy;
        InterlockedExchange(&g_fx_hard_n, n + 1);
        ok = 1;
    }
    ReleaseSRWLockExclusive(&g_fx_hard_lock);
    return ok;
}

int sh_fx_hard_count(void) { return (int)g_fx_hard_n; }

void sh_fx_hard_reset(void)
{
    int i;
    AcquireSRWLockExclusive(&g_fx_hard_lock);
    for (i = 0; i < (int)g_fx_hard_n; i++) { free(g_fx_hard[i]); g_fx_hard[i] = NULL; }
    InterlockedExchange(&g_fx_hard_n, 0);
    ReleaseSRWLockExclusive(&g_fx_hard_lock);
}

/* Three maps keyed by a 32-bit value: launches by projectile spawn id, last hits and deaths by victim handle.
 * Each grows (open addressing, at most half full) and drops a record when the handle table releases its entity
 * (rec_gone), so none has a count of its own. */
typedef struct rec_map {
    uint32_t *keys;          /* key + 1; 0 = empty */
    uint8_t  *vals;
    size_t    vsize;
    uint32_t  cap, n;        /* cap: a power of two, or 0 */
} rec_map;

typedef struct launch_val { int mod; sh_script_handle owner; int has_gravity; float gravity; } launch_val;
#include "../ai/script_api_ai_combat.h"
#include "../ai/script_ai_modifiers.h"
typedef struct hit_val { sh_script_handle attacker; char *decl; twitch_profile *twitch; int ragdoll_armed; } hit_val;

static SRWLOCK g_rec_lock = SRWLOCK_INIT;
static rec_map g_launch = { NULL, NULL, sizeof(launch_val), 0, 0 };
static rec_map g_hits = { NULL, NULL, sizeof(hit_val), 0, 0 };
static volatile LONG g_armed_ragdolls;
static rec_map g_dead = { NULL, NULL, 1, 0, 0 };
static sh_script_handle g_fire_owner;    /* ai:fire waiting for its own launch, 0 none */
static int g_fire_mod;
static DWORD g_fire_thread;
static uint32_t g_fire_id = SH_SCRIPT_SPAWN_ID_NONE;
static int   g_fire_from;                /* 1: that launch starts at g_fire_origin, heading along g_fire_axis */
static float g_fire_origin[3], g_fire_axis[9];

static uint32_t rec_slot(const rec_map *m, uint32_t key)
{
    uint32_t h = key + 1;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    return h & (m->cap - 1);
}

/* The value of key, or NULL. Lock held. */
static void *rec_get(const rec_map *m, uint32_t key)
{
    uint32_t s;
    if (!m->cap) return NULL;
    for (s = rec_slot(m, key); m->keys[s]; s = (s + 1) & (m->cap - 1))
        if (m->keys[s] == key + 1) return m->vals + (size_t)s * m->vsize;
    return NULL;
}

static int rec_grow(rec_map *m)
{
    rec_map g = *m;
    uint32_t i;
    g.cap = m->cap ? m->cap * 2 : 64;
    if (g.cap <= m->cap) return 0;
    g.keys = (uint32_t *)calloc(g.cap, sizeof *g.keys);
    g.vals = (uint8_t *)calloc(g.cap, g.vsize);
    if (!g.keys || !g.vals) { free(g.keys); free(g.vals); return 0; }
    for (i = 0; i < m->cap; i++) {
        uint32_t s;
        if (!m->keys[i]) continue;
        for (s = rec_slot(&g, m->keys[i] - 1); g.keys[s]; s = (s + 1) & (g.cap - 1)) {}
        g.keys[s] = m->keys[i];
        memcpy(g.vals + (size_t)s * g.vsize, m->vals + (size_t)i * m->vsize, m->vsize);
    }
    free(m->keys);
    free(m->vals);
    *m = g;
    return 1;
}

/* The value of key, made (zeroed) when missing; NULL without memory. Lock held. */
static void *rec_put(rec_map *m, uint32_t key)
{
    uint32_t s;
    void *v = rec_get(m, key);
    if (v) return v;
    if ((m->n + 1) * 2 > m->cap && !rec_grow(m)) return NULL;
    for (s = rec_slot(m, key); m->keys[s]; s = (s + 1) & (m->cap - 1)) {}
    m->keys[s] = key + 1;
    memset(m->vals + (size_t)s * m->vsize, 0, m->vsize);
    m->n++;
    return m->vals + (size_t)s * m->vsize;
}

/* Drop key, shifting the run after it back. Lock held. */
static void rec_del(rec_map *m, uint32_t key)
{
    uint32_t mask, s, j;
    if (!m->cap) return;
    mask = m->cap - 1;
    for (s = rec_slot(m, key); m->keys[s] != key + 1; s = (s + 1) & mask)
        if (!m->keys[s]) return;
    j = s;
    for (;;) {
        uint32_t k;
        j = (j + 1) & mask;
        if (!m->keys[j]) break;
        k = rec_slot(m, m->keys[j] - 1);
        if (s <= j ? (s < k && k <= j) : (s < k || k <= j)) continue;
        m->keys[s] = m->keys[j];
        memcpy(m->vals + (size_t)s * m->vsize, m->vals + (size_t)j * m->vsize, m->vsize);
        s = j;
    }
    m->keys[s] = 0;
    m->n--;
}

static void rec_free(rec_map *m)
{
    free(m->keys);
    free(m->vals);
    m->keys = NULL;
    m->vals = NULL;
    m->cap = m->n = 0;
}

/* A last hit's decl text goes with its record. Lock held. */
static void hit_forget(sh_script_handle h)
{
    hit_val *v = (hit_val *)rec_get(&g_hits, h);
    if (v) {
        if (v->ragdoll_armed) InterlockedDecrement(&g_armed_ragdolls);
        free(v->decl);
        free(v->twitch);
    }
    rec_del(&g_hits, h);
}

static void hits_free(void)
{
    uint32_t i;
    for (i = 0; i < g_hits.cap; i++) if (g_hits.keys[i]) {
        hit_val *v = (hit_val *)(g_hits.vals + (size_t)i * g_hits.vsize);
        if (v->twitch && sh_script_handle_entity(g_hits.keys[i] - 1) == v->twitch->owner)
            *v->twitch->weight = v->twitch->base;
        free(v->twitch);
        free(v->decl);
    }
    rec_free(&g_hits);
    InterlockedExchange(&g_armed_ragdolls, 0);
}

int sh_script_combat_ragdolls_pending(void)
{
    return ReadAcquire(&g_armed_ragdolls) != 0;
}

int sh_script_combat_ragdoll_armed(sh_script_handle owner, int arm)
{
    hit_val *v;
    int changed = 0;
    if (!owner) return 0;
    AcquireSRWLockExclusive(&g_rec_lock);
    v = (hit_val *)(arm ? rec_put(&g_hits, owner) : rec_get(&g_hits, owner));
    if (v && v->ragdoll_armed != arm) {
        v->ragdoll_armed = arm;
        InterlockedExchangeAdd(&g_armed_ragdolls, arm ? 1 : -1);
        changed = 1;
    }
    ReleaseSRWLockExclusive(&g_rec_lock);
    return changed;
}

int sh_script_combat_ragdoll_hit(sh_script_handle owner, int result, int on_host)
{
    return on_host && result >= 3 && sh_script_combat_ragdoll_armed(owner, 0);
}

/* The handle table released an entity: its records go. */
static void rec_gone(sh_script_handle h, uint32_t spawn_id)
{
    AcquireSRWLockExclusive(&g_rec_lock);
    rec_del(&g_launch, spawn_id);
    hit_forget(h);
    rec_del(&g_dead, h);
    ReleaseSRWLockExclusive(&g_rec_lock);
}

void sh_script_combat_reset(void)
{
    AcquireSRWLockExclusive(&g_rec_lock);
    rec_free(&g_launch);
    hits_free();
    rec_free(&g_dead);
    g_fire_owner = 0;
    g_fire_id = SH_SCRIPT_SPAWN_ID_NONE;
    ReleaseSRWLockExclusive(&g_rec_lock);
    if (CE(beam_reset)) g_ce.beam_reset();
    if (CE(decal_reset)) g_ce.decal_reset();
    sh_fx_hard_reset();
    sh_script_handles_on_gone(rec_gone);
}

void sh_script_combat_note_launch(uint32_t spawn_id, sh_script_handle owner, int mod)
{
    launch_val *v;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || mod < 0) return;
    AcquireSRWLockExclusive(&g_rec_lock);
    v = (launch_val *)rec_put(&g_launch, spawn_id);
    if (v) { v->mod = mod; v->owner = owner; }
    if (owner && owner == g_fire_owner && GetCurrentThreadId() == g_fire_thread && mod == g_fire_mod)
        g_fire_id = spawn_id;
    ReleaseSRWLockExclusive(&g_rec_lock);
}

sh_script_handle sh_script_combat_launch(uint32_t spawn_id, sh_script_handle owner, int mod)
{
    sh_script_handle p;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE || mod < 0) return 0;
    p = sh_script_handles_find(spawn_id, NULL);
    if (!p) p = sh_script_handles_ref(spawn_id);
    if (!p) return 0;   /* no handle, no record: nothing would release it */
    sh_script_combat_note_launch(spawn_id, owner, mod);
    return p;
}

int sh_script_combat_launched(uint32_t spawn_id, int *mod, sh_script_handle *owner)
{
    const launch_val *v;
    int found = 0;
    if (spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    AcquireSRWLockShared(&g_rec_lock);
    v = (const launch_val *)rec_get(&g_launch, spawn_id);
    if (v) {
        if (mod) *mod = v->mod;
        if (owner) *owner = v->owner;
        found = 1;
    }
    ReleaseSRWLockShared(&g_rec_lock);
    return found;
}

int sh_script_combat_launches(void)
{
    int n;
    AcquireSRWLockShared(&g_rec_lock);
    n = (int)g_launch.n;
    ReleaseSRWLockShared(&g_rec_lock);
    return n;
}

static float attacker_damage_scale(void *attacker)
{
    if (!attacker || sh_script_api_kind(attacker) != SH_SCRIPT_KIND_AI) return 1.0f;
    __try { return sh_ai_damage_scale(attacker, NULL); }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
              EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return 1.0f; }
}

/* The launch hook asks before it lets the engine launch: 1 with the place and
 * axis ai:fire wants its own launch to start from (a tag of the model; the
 * engine's event knows joints only and would start at the demon's origin). */
int sh_script_combat_launch_from(sh_script_handle owner, void *actor, void *projectile, int *mod, float origin[3], float axis[9])
{
    int have, scripted;
    AcquireSRWLockExclusive(&g_rec_lock);
    /* Native AI jobs may launch for the same actor on a worker thread. */
    have = owner && owner == g_fire_owner && g_fire_thread == GetCurrentThreadId();
    scripted = have;
    if (have) *mod = g_fire_mod;
    have = have && g_fire_from == 1;
    if (have) {
        memcpy(origin, g_fire_origin, sizeof g_fire_origin);
        memcpy(axis, g_fire_axis, sizeof g_fire_axis);
        g_fire_from = 2;                 /* taken: the projectile started there */
    }
    ReleaseSRWLockExclusive(&g_rec_lock);
    /* ae_launchProjectileAtTarget skips the native throw multiplier.
     * Set it before Launch, even when the event supplies its own joint. */
    if (scripted && projectile && actor) {
        float scale = attacker_damage_scale(actor);
        __try { memcpy((uint8_t *)projectile + SH_COMBAT_PROJ_SCALE, &scale, sizeof scale); }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
              EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { }
    }
    return have ? SH_LAUNCH_OVERRIDE : scripted ? SH_LAUNCH_JOINT : SH_LAUNCH_NATIVE;
}

/* ai:fire: catch the launch its own event makes (the event runs at once on
 * this thread, and the launch hook reports it before the event returns). */
static void fire_begin(sh_script_handle owner, int mod, const float *origin, const float *axis)
{
    AcquireSRWLockExclusive(&g_rec_lock);
    g_fire_owner = owner;
    g_fire_mod = mod;
    g_fire_thread = GetCurrentThreadId();
    g_fire_id = SH_SCRIPT_SPAWN_ID_NONE;
    g_fire_from = origin && axis;
    if (g_fire_from) {
        memcpy(g_fire_origin, origin, sizeof g_fire_origin);
        memcpy(g_fire_axis, axis, sizeof g_fire_axis);
    }
    ReleaseSRWLockExclusive(&g_rec_lock);
}

static uint32_t fire_end(int *started_there)
{
    uint32_t id;
    AcquireSRWLockExclusive(&g_rec_lock);
    id = g_fire_id;
    if (started_there) *started_there = g_fire_from == 2;
    g_fire_from = 0;
    g_fire_owner = 0;
    g_fire_id = SH_SCRIPT_SPAWN_ID_NONE;
    ReleaseSRWLockExclusive(&g_rec_lock);
    return id;
}

static float twitch_scale(const twitch_profile *p, const char *decl, float damage)
{
    size_t i;
    float scale = 1;
    int matched = 0;
    for (i = 0; i < p->count; i++) {
        const twitch_row *r = p->rows + i;
        if (r->decl) {
            if (decl && !_stricmp(decl, r->decl)) return r->scale;
        } else if (!matched && damage <= r->limit) {
            scale = r->scale;
            matched = 1;
        }
    }
    return scale;
}

void sh_script_combat_note_hit(sh_script_handle victim, const char *decl, sh_script_handle attacker, float damage)
{
    hit_val *v;
    char *copy;
    if (!victim) return;
    copy = _strdup(decl ? decl : "");
    AcquireSRWLockExclusive(&g_rec_lock);
    v = (hit_val *)rec_put(&g_hits, victim);
    if (v) {
        if (v->twitch) *v->twitch->weight = v->twitch->base * twitch_scale(v->twitch, decl, damage);
        v->attacker = attacker;
        free(v->decl);
        v->decl = copy;
        copy = NULL;
    }
    ReleaseSRWLockExclusive(&g_rec_lock);
    free(copy);
}

int sh_script_combat_last_hit(sh_script_handle victim, char **decl, sh_script_handle *attacker)
{
    const hit_val *v;
    int found = 0;
    if (decl) *decl = NULL;
    if (attacker) *attacker = 0;
    if (!victim) return 0;
    AcquireSRWLockShared(&g_rec_lock);
    v = (const hit_val *)rec_get(&g_hits, victim);
    if (v && v->decl) {
        if (decl) *decl = _strdup(v->decl ? v->decl : "");
        if (attacker) *attacker = v->attacker;
        found = 1;
    }
    ReleaseSRWLockShared(&g_rec_lock);
    return found;
}

int sh_script_combat_first_death(sh_script_handle victim)
{
    int first = 0;
    if (!victim) return 0;
    AcquireSRWLockExclusive(&g_rec_lock);
    if (!rec_get(&g_dead, victim)) { (void)rec_put(&g_dead, victim); first = 1; }
    ReleaseSRWLockExclusive(&g_rec_lock);
    return first;
}

int sh_script_combat_parse_collision(const uint8_t *collision, sh_proj_collision_info *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!collision) return 0;
    memcpy(out->point,  collision + SH_COMBAT_TRACE_POINT,  sizeof out->point);
    memcpy(out->normal, collision + SH_COMBAT_TRACE_NORMAL, sizeof out->normal);
    memcpy(&out->surface_flags,   collision + SH_COMBAT_TRACE_SURF_FLAGS, sizeof out->surface_flags);
    memcpy(&out->surface_type,    collision + SH_COMBAT_TRACE_SURF_TYPE,  sizeof out->surface_type);
    memcpy(&out->model_feature,   collision + SH_COMBAT_TRACE_MODEL_FEAT, sizeof out->model_feature);
    memcpy(&out->victim_spawn_id, collision + SH_COMBAT_TRACE_VICTIM_SID, sizeof out->victim_spawn_id);
    memcpy(&out->body_id,         collision + SH_COMBAT_TRACE_BODY_ID,    sizeof out->body_id);
    out->has_trace = 1;
    out->skip_noimpact = (out->surface_flags & 1) != 0 ? 1 : 0;
    return 1;
}

int sh_script_combat_post_proj_impact(sh_script_handle projectile, const char *decl, sh_script_handle owner,
                                      sh_script_handle victim, const sh_proj_collision_info *col)
{
    sh_script_event ev;
    if (!projectile || !sh_script_hook_active(SH_SCRIPT_HOOK_PROJECTILE_IMPACT)) return 0;
    if (col && col->skip_noimpact) return 0;
    memset(&ev, 0, sizeof ev);
    ev.kind = SH_SCRIPT_EV_PROJ_IMPACT;
    ev.self = projectile;
    ev.other = owner;
    ev.third = victim;
    ev.text = decl;
    if (col && col->has_trace) {
        memcpy(ev.vec, col->point, 3 * sizeof(float));
        memcpy(ev.vec + 3, col->normal, 3 * sizeof(float));
        ev.flags |= SH_SCRIPT_EVF_VEC;
        ev.extra[0] = col->body_id;
        ev.extra[1] = col->surface_type;
        ev.extra[2] = col->model_feature;
    }
    return sh_script_hook_post(SH_SCRIPT_HOOK_PROJECTILE_IMPACT, &ev);
}

static int nil1(lua_State *L)
{
    lua_pushnil(L);
    return 1;
}

static int bool1(lua_State *L, int b)
{
    lua_pushboolean(L, b);
    return 1;
}

static const sh_script_engine *eng(void)
{
    return sh_script_api_engine();
}

/* A decl of this mod by its mod-relative name. NULL when the combat engine is
 * not available (the call answers nil); a refusal when the mod has no such
 * decl. */
static void *check_decl(lua_State *L, int arg, const char *call, const char *type, const char *what)
{
    const char *full;
    void *decl;
    int is_game = 0;
    if (lua_type(L, arg) != LUA_TSTRING && !lua_isuserdata(L, arg))
        sh_script_refuse(L, "\"%s\" needs %s (the name of a %s decl of this mod, or of DOOM's with native(name)), "
                            "got %s", call, what, type, lua_isnoneornil(L, arg) ? "nothing" : luaL_typename(L, arg));
    full = sh_script_check_name(L, arg, call, 1, &is_game);
    if (!CE(decl)) return NULL;
    decl = g_ce.decl(type, full);
    if (!decl && is_game)
        sh_script_refuse(L, "\"%s\" found no %s decl named %s in the game", call, type, full);
    if (!decl)
        sh_script_refuse(L, "\"%s\" found no %s decl \"%s\" in this mod; check the name and that the file is under "
                            "decls\\%s", call, type, lua_tostring(L, arg), type);
    return decl;
}

/* The entity that deals the damage: one of the mod's own, any alive player
 * (for weapon mod scripts crediting kills/damage to the shooter), or the world
 * when none is given. NULL when it cannot be had (removed, or no world). */
static void *opt_attacker(lua_State *L, int arg, const char *call)
{
    if (lua_isnoneornil(L, arg)) return CE(world) ? g_ce.world() : NULL;
    if (!luaL_testudata(L, arg, "entity"))
        sh_script_refuse(L, "\"%s\" needs the attacker as an entity, got %s", call,
                         lua_type(L, arg) == LUA_TSTRING ? "text" : luaL_typename(L, arg));
    return sh_script_api_entity(L, arg, call, NULL);
}

static void origin_of(void *ent, float out[3])
{
    const sh_script_engine *e = eng();
    out[0] = out[1] = out[2] = 0;
    if (ent && e && e->origin) e->origin(ent, out);
}

static float vlen(const float v[3])
{
    return (float)sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
}

static int normalize(float v[3])
{
    float n = vlen(v);
    if (!(n > 1e-6f)) return 0;
    v[0] /= n; v[1] /= n; v[2] /= n;
    return 1;
}

/* Direction to angles (pitch, yaw, roll in degrees; pitch down is positive). */
static void dir_angles(const float d[3], float out[3])
{
    double h = sqrt((double)d[0] * d[0] + (double)d[1] * d[1]);
    out[0] = d[2] == 0.0f ? 0.0f : (float)(-atan2((double)d[2], h) * 180.0 / PI);
    out[1] = d[1] == 0.0f && d[0] >= 0.0f ? 0.0f : (float)(atan2((double)d[1], (double)d[0]) * 180.0 / PI);
    out[2] = 0;
}

/* Angles (pitch, yaw, roll) to the forward direction. */
static void angles_forward(const float a[3], float out[3])
{
    double p = a[0] * PI / 180.0, y = a[1] * PI / 180.0;
    out[0] = (float)(cos(p) * cos(y));
    out[1] = (float)(cos(p) * sin(y));
    out[2] = (float)(-sin(p));
}

/* Forward, left, up from a direction (an effect turned to face it). */
static void dir_axis(const float f[3], float ax[9])
{
    float up[3] = { 0, 0, 1 }, l[3];
    memcpy(ax, f, 12);
    if (fabsf(f[2]) > 0.999f) { up[0] = 1; up[2] = 0; }
    l[0] = up[1] * f[2] - up[2] * f[1];
    l[1] = up[2] * f[0] - up[0] * f[2];
    l[2] = up[0] * f[1] - up[1] * f[0];
    normalize(l);
    memcpy(ax + 3, l, 12);
    ax[6] = f[1] * l[2] - f[2] * l[1];
    ax[7] = f[2] * l[0] - f[0] * l[2];
    ax[8] = f[0] * l[1] - f[1] * l[0];
}

/* Damage from a script. When the script names the attacker and the victim is an actor (a player, a bot or a
 * demon), the victim's own Damage takes it with the attacker as inflictor and attacker, so the game's team rule
 * (idAI2 Damage_Calculate, VK 0x1403FB1D0), its percepts and its kill credit see the attacker. Anything else gets
 * its own `damage` event (decl, from direction, no radius, full multiplier, the attacker as activator).
 * 1 when the engine ran it. */
static int damage_event(void *victim, void *decl, const float dir[3], void *attacker, int named_attacker)
{
    sh_script_earg a[6];
    float ang[3];
    if (named_attacker && g_ce.actor_damage && g_ce.actor_damage(victim, decl, attacker, attacker, dir)) return 1;
    dir_angles(dir, ang);
    memset(a, 0, sizeof a);
    a[0].type = 'd'; a[0].p = decl;
    a[1].type = 'a'; memcpy(a[1].v, ang, 12);
    a[2] = sh_script_earg_float(0.0f);
    a[3] = sh_script_earg_float(named_attacker ? attacker_damage_scale(attacker) : 1.0f);
    a[4] = sh_script_earg_entity(attacker);
    a[5] = sh_script_earg_int(0);
    return sh_script_api_event(victim, "damage", a, 6, NULL);
}

/* What damage() answers: for a demon or a player whose health reads, true when its health fell (a hit the game's
 * rules stop answers false). The game applies the hit inside the call, since idAI2's Damage defers only inside the
 * AI think phase (VK 0x145B147A8) and the script tick runs after it. Anything without health answers whether the
 * engine ran the damage. */
static int damage_landed(void *victim, void *decl, const float dir[3], void *attacker, int named_attacker)
{
    float before = 0, after = 0, max = 0;
    int measured = sh_script_api_health(victim, &before, &max);
    if (!damage_event(victim, decl, dir, attacker, named_attacker)) return 0;
    if (!measured) return 1;
    return sh_script_api_health(victim, &after, &max) && after < before;
}

/* damage(e, damage, [attacker], [from]) and e:damage(damage, [attacker], [from]) */
int sh_script_combat_apply_damage(lua_State *L, int target, const char *call)
{
    float from[3], to[3], dir[3];
    int have_from;
    void *decl, *victim, *attacker;
    victim = sh_script_api_entity(L, target, call, NULL);
    decl = check_decl(L, target + 1, call, "damage", "the damage");
    attacker = opt_attacker(L, target + 2, call);
    have_from = !lua_isnoneornil(L, target + 3) && sh_script_api_check_point(L, target + 3, call, "where the damage comes from", from);
    if (!victim || !decl || !attacker) return bool1(L, 0);
    origin_of(victim, to);
    if (!have_from) {
        if (lua_isnoneornil(L, target + 2)) { from[0] = to[0]; from[1] = to[1]; from[2] = to[2] + 1; }
        else origin_of(attacker, from);
    }
    dir[0] = to[0] - from[0]; dir[1] = to[1] - from[1]; dir[2] = to[2] - from[2];
    if (!normalize(dir)) { dir[0] = 0; dir[1] = 0; dir[2] = -1; }
    return bool1(L, damage_landed(victim, decl, dir, attacker, !lua_isnoneornil(L, target + 2)));
}

static void *resolve_damage_spec(lua_State *L, int idx, const char *call, const char *what)
{
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) == LUA_TSTRING) {
        const char *s = lua_tostring(L, idx);
        const char *preset = sh_script_combat_archetype_decl(s);
        if (preset) {
            void *d;
            if (!CE(decl)) return NULL;
            d = g_ce.decl("damage", preset);
            if (!d) {
                if (!_stricmp(s, "melee")) d = g_ce.decl("damage", "damage/zion/player/sp/fists");
                else if (!_stricmp(s, "heavy_melee")) d = g_ce.decl("damage", "damage/zion/player/sp/fists_berserk");
                else if (!_stricmp(s, "explosive")) d = g_ce.decl("damage", "damage/mapobjects/explosive/propane_tank");
                else if (!_stricmp(s, "fire")) d = g_ce.decl("damage", "damage/hazard/fire");
                else if (!_stricmp(s, "chainsaw")) d = g_ce.decl("damage", "damage/chainsaw/slash");
            }
            if (!d)
                sh_script_refuse(L, "\"%s\" found no stock damage decl \"%s\" for archetype \"%s\"", call, preset, s);
            return d;
        }
        if (s && !_strnicmp(s, "damage/", 7)) {
            void *d;
            if (!CE(decl)) return NULL;
            d = g_ce.decl("damage", s);
            if (d) return d;
        }
    }
    return check_decl(L, idx, call, "damage", what);
}

static void resolve_gore_spec(lua_State *L, int idx, const char *call, int *has_gore, void **gore_decl)
{
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) == LUA_TBOOLEAN) {
        if (!lua_toboolean(L, idx)) { *has_gore = 1; *gore_decl = NULL; }
        return;
    }
    if (lua_type(L, idx) == LUA_TSTRING) {
        const char *s = lua_tostring(L, idx);
        const char *preset = sh_script_combat_gore_decl(s);
        if (preset) {
            *has_gore = 1;
            if (!preset[0]) { *gore_decl = NULL; return; }
            if (!CE(decl)) { *gore_decl = NULL; return; }
            *gore_decl = g_ce.decl("gorebehavior", preset);
            if (!*gore_decl)
                sh_script_refuse(L, "\"%s\" found no stock gorebehavior decl \"%s\" for gore preset \"%s\"",
                                 call, preset, s);
            return;
        }
        if (s && !_strnicmp(s, "gorebehavior/", 13)) {
            void *d;
            *has_gore = 1;
            if (!CE(decl)) { *gore_decl = NULL; return; }
            d = g_ce.decl("gorebehavior", s);
            if (d) { *gore_decl = d; return; }
        }
    }
    if (lua_type(L, idx) == LUA_TSTRING || lua_isuserdata(L, idx)) {
        *has_gore = 1;
        *gore_decl = check_decl(L, idx, call, "gorebehavior", "the gore behavior");
        return;
    }
    sh_script_refuse(L, "\"%s\" needs gore as a preset name, gorebehavior decl name or false, got %s",
                     call, luaL_typename(L, idx));
}

static int damage_event_scaled(void *victim, void *decl, const float dir[3], void *attacker, float scale)
{
    sh_script_earg a[6];
    float ang[3];
    dir_angles(dir, ang);
    memset(a, 0, sizeof a);
    a[0].type = 'd'; a[0].p = decl;
    a[1].type = 'a'; memcpy(a[1].v, ang, 12);
    a[2] = sh_script_earg_float(0.0f);
    a[3] = sh_script_earg_float(attacker_damage_scale(attacker) * scale);
    a[4] = sh_script_earg_entity(attacker);
    a[5] = sh_script_earg_int(0);
    return sh_script_api_event(victim, "damage", a, 6, NULL);
}

/* damage_hit(target, options) and e:damage_hit(options) -> boolean
 * Weapon-agnostic damage mapping: routes through a stock archetype decl (baseDamageDecl +0x670 / declGoreBehavior)
 * with per-hit temporary idDamageParms overrides (amount, gore, impulse, falter, force_gib) and zero decl mutation. */
int sh_script_combat_apply_hit(lua_State *L, void *victim)
{
    void *decl = NULL, *arch_decl = NULL, *attacker, *inflictor;
    sh_script_damage_hit hit;
    float dir[3] = { 0, 0, -1 }, from[3], pt[3], to[3];
    int have_dir = 0, have_from = 0, have_point = 0, named_attacker = 0;
    int measured, ok = 0;
    float before = 0, after = 0, max = 0;

    if (lua_type(L, 2) != LUA_TTABLE)
        sh_script_refuse(L, "\"damage_hit\" needs an options table, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    memset(&hit, 0, sizeof hit);
    hit.scale = 1.0f;

    lua_getfield(L, 2, "damage");
    if (!lua_isnil(L, -1)) decl = resolve_damage_spec(L, -1, "damage_hit", "the damage");
    lua_pop(L, 1);

    lua_getfield(L, 2, "archetype");
    if (!lua_isnil(L, -1)) {
        arch_decl = resolve_damage_spec(L, -1, "damage_hit", "the damage archetype");
    } else if (!decl) {
        lua_pushliteral(L, "melee");
        arch_decl = resolve_damage_spec(L, -1, "damage_hit", "the damage archetype");
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    if (!decl) decl = arch_decl;
    else if (arch_decl && arch_decl != decl) hit.threat_base_decl = arch_decl;

    lua_getfield(L, 2, "amount");
    if (!lua_isnil(L, -1)) {
        double v = sh_script_api_check_number(L, -1, "damage_hit", "amount");
        if (!(v >= 0.0)) sh_script_refuse(L, "\"damage_hit\" needs amount of 0 or more, got %g", v);
        hit.has_amount = 1;
        hit.amount = (float)v;
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "scale");
    if (!lua_isnil(L, -1)) {
        double v = sh_script_api_check_number(L, -1, "damage_hit", "scale");
        if (!(v >= 0.0)) sh_script_refuse(L, "\"damage_hit\" needs scale of 0 or more, got %g", v);
        hit.scale = (float)v;
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "attacker");
    if (!lua_isnil(L, -1)) {
        named_attacker = 1;
        attacker = opt_attacker(L, lua_gettop(L), "damage_hit");
    } else {
        attacker = CE(world) ? g_ce.world() : NULL;
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "inflictor");
    if (!lua_isnil(L, -1)) {
        if (!luaL_testudata(L, -1, "entity"))
            sh_script_refuse(L, "\"damage_hit\" needs inflictor as an entity, got %s", luaL_typename(L, -1));
        inflictor = sh_script_api_entity(L, -1, "damage_hit", NULL);
    } else {
        inflictor = attacker;
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "dir");
    if (!lua_isnil(L, -1)) {
        sh_script_api_check_vec(L, -1, "damage_hit", "dir", dir);
        if (!normalize(dir)) sh_script_refuse(L, "\"damage_hit\" needs a non-zero dir vector");
        have_dir = 1;
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "from");
    if (!lua_isnil(L, -1)) {
        have_from = sh_script_api_check_point(L, -1, "damage_hit", "from", from);
        if (have_from) {
            hit.has_from = 1;
            memcpy(hit.from, from, sizeof hit.from);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "point");
    if (!lua_isnil(L, -1)) {
        sh_script_api_check_vec(L, -1, "damage_hit", "point", pt);
        have_point = 1;
        hit.has_point = 1;
        memcpy(hit.point, pt, sizeof hit.point);
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "gore");
    if (!lua_isnil(L, -1)) resolve_gore_spec(L, -1, "damage_hit", &hit.has_gore, &hit.gore_decl);
    lua_pop(L, 1);

    lua_getfield(L, 2, "impulse");
    if (!lua_isnil(L, -1)) {
        double v = sh_script_api_check_number(L, -1, "damage_hit", "impulse");
        if (!(v >= 0.0)) sh_script_refuse(L, "\"damage_hit\" needs impulse of 0 or more, got %g", v);
        hit.has_impulse = 1;
        hit.impulse = (float)v;
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "falter");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) == LUA_TBOOLEAN) {
            hit.has_falter = 1;
            hit.falter_scale = lua_toboolean(L, -1) ? 1.0f : 0.0f;
        } else if (lua_type(L, -1) == LUA_TNUMBER) {
            double v = sh_script_api_check_number(L, -1, "damage_hit", "falter");
            if (!(v >= 0.0)) sh_script_refuse(L, "\"damage_hit\" needs falter of 0 or more, got %g", v);
            hit.has_falter = 1;
            hit.falter_scale = (float)v;
        } else {
            sh_script_refuse(L, "\"damage_hit\" needs falter as a boolean or number, got %s", luaL_typename(L, -1));
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "force_gib");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TBOOLEAN)
            sh_script_refuse(L, "\"damage_hit\" needs force_gib as a boolean, got %s", luaL_typename(L, -1));
        hit.has_force_gib = 1;
        hit.force_gib = lua_toboolean(L, -1) ? 1 : 0;
    }
    lua_pop(L, 1);

    if (!victim || !decl || !attacker || !inflictor) return bool1(L, 0);

    if (!have_dir) {
        origin_of(victim, to);
        if (have_from) {
            dir[0] = to[0] - from[0]; dir[1] = to[1] - from[1]; dir[2] = to[2] - from[2];
        } else if (named_attacker) {
            origin_of(attacker, from);
            dir[0] = to[0] - from[0]; dir[1] = to[1] - from[1]; dir[2] = to[2] - from[2];
        } else if (have_point) {
            dir[0] = to[0] - pt[0]; dir[1] = to[1] - pt[1]; dir[2] = to[2] - pt[2];
        } else {
            dir[0] = 0; dir[1] = 0; dir[2] = -1;
        }
        if (!normalize(dir)) { dir[0] = 0; dir[1] = 0; dir[2] = -1; }
    }

    measured = sh_script_api_health(victim, &before, &max);
    if (CE(actor_damage_ex)) ok = g_ce.actor_damage_ex(victim, decl, inflictor, attacker, dir, &hit);
    if (!ok && named_attacker && CE(actor_damage)) ok = g_ce.actor_damage(victim, decl, inflictor, attacker, dir);
    if (!ok) ok = damage_event_scaled(victim, decl, dir, attacker, hit.scale);
    if (!ok) return bool1(L, 0);
    if (!measured) return bool1(L, 1);
    return bool1(L, sh_script_api_health(victim, &after, &max) && after < before);
}

static int l_draw_beam(lua_State *L);
static int l_project_decal(lua_State *L);
static const char *render_string(lua_State *L, int opts, const char *key, const char *fallback);

static void hit_visual(lua_State *L, lua_CFunction fn, const char *name, const float a[3], const float b[3])
{
    lua_pushcfunction(L, fn);
    if (fn == l_project_decal) lua_pushstring(L, name);
    sh_script_api_push_vec(L, a);
    sh_script_api_push_vec(L, b);
    if (fn == l_draw_beam) lua_pushstring(L, name);
    lua_call(L, 3, 0);
}

static int l_hitscan(lua_State *L)
{
    const sh_script_engine *e = eng();
    float from[3], dir[3], axes[9];
    int have = sh_script_api_check_point(L, 2, "hitscan", "where the shot starts", from);
    sh_script_api_check_vec(L, 3, "hitscan", "the direction", dir);
    if (!normalize(dir)) return sh_script_refuse(L, "\"hitscan\" needs a direction that is not zero");
    void *decl = check_decl(L, 4, "hitscan", "damage", "the damage");
    int opts = render_opts(L, 5);
    float range = render_float(L, opts, "range", 8192);
    float spread = render_float(L, opts, "spread", 0);
    lua_Integer count = 1;
    if (opts && lua_getfield(L, opts, "count") != LUA_TNIL) count = luaL_checkinteger(L, -1);
    if (opts) lua_pop(L, 1);
    if (range < 1) return sh_script_refuse(L, "\"hitscan\" needs a range of at least 1, got %g", range);
    if (spread < 0 || spread > 180 || count < 1 || count > 4096)
        return sh_script_refuse(L, "hitscan needs spread from 0 to 180 degrees and count from 1 to 4096");
    const char *decal = render_string(L, opts, "decal", NULL);
    const char *tracer = render_string(L, opts, "tracer_decl", NULL);
    int named = !lua_isnoneornil(L, 1);
    void *attacker = opt_attacker(L, 1, "hitscan");
    if (!have || !decl || !attacker || !e || !e->trace) return nil1(L);
    uint32_t ignore = named && e->spawn_id ? e->spawn_id(attacker) : SH_SCRIPT_SPAWN_ID_NONE;
    dir_axis(dir, axes);
    /* Equal solid-angle samples in a cone, deterministic on every peer. */
    if (count > 1) lua_createtable(L, (int)count, 0);
    for (int i = 0; i < count; ++i) {
        float ray[3], to[3];
        double phase = i * PI * (3 - sqrt(5.0));
        double z = 1 - ((double)i + .5) / count * (1 - cos(spread * PI / 180));
        double radius = sqrt(fmax(0, 1 - z*z));
        for (int j = 0; j < 3; ++j) {
            ray[j] = (float)(dir[j]*z + radius*(cos(phase)*axes[j+3] + sin(phase)*axes[j+6]));
            to[j] = from[j] + ray[j] * range;
        }
        sh_script_trace t;
        int impact = e->trace(from, to, ignore, &t) && t.fraction < 1;
        if (tracer) hit_visual(L, l_draw_beam, tracer, from, impact ? t.end : to);
        if (!impact) {
            if (count == 1) return nil1(L);
            lua_pushboolean(L, 0);
        } else {
            if (decal && vlen(t.normal) > 1e-6f) hit_visual(L, l_project_decal, decal, t.end, t.normal);
            void *hit = t.hit_spawn_id != SH_SCRIPT_SPAWN_ID_NONE && t.hit_spawn_id != SH_SCRIPT_SPAWN_ID_WORLD &&
                        e->resolve ? e->resolve(t.hit_spawn_id) : NULL;
            lua_createtable(L, 0, 3);
            sh_script_api_push_vec(L, t.end); lua_setfield(L, -2, "position");
            sh_script_api_push_vec(L, t.normal); lua_setfield(L, -2, "normal");
            if (hit) {
                sh_script_api_push_engine_entity(L, hit); lua_setfield(L, -2, "entity");
                if (i && named) attacker = opt_attacker(L, 1, "hitscan");
                if (attacker) damage_event(hit, decl, ray, attacker, named);
            }
        }
        if (count > 1) lua_rawseti(L, -2, i+1);
    }
    return 1;
}

/* radius_damage(pos, damage, [attacker]) */
static int l_radius_damage(lua_State *L)
{
    float pos[3];
    int have = sh_script_api_check_point(L, 1, "radius_damage", "the center", pos);
    void *decl = check_decl(L, 2, "radius_damage", "damage", "the damage");
    void *attacker = opt_attacker(L, 3, "radius_damage");
    if (!have || !decl || !attacker || !CE(radius_damage)) return bool1(L, 0);
    return bool1(L, g_ce.radius_damage(pos, decl, attacker, attacker));
}

/* Call the API's own spawn (its ownership and the engine's room) with name, pos, yaw.
 * Leaves the entity (or nil) on the stack. */
static void call_spawn(lua_State *L, int name_arg, const float pos[3], double yaw)
{
    if (lua_getglobal(L, "entity") != LUA_TTABLE)
        sh_script_refuse(L, "the effect needs the entity module");
    lua_getfield(L, -1, "spawn");
    lua_remove(L, -2);
    if (!lua_iscfunction(L, -1))
        sh_script_refuse(L, "the effect needs entity.spawn");
    lua_pushvalue(L, name_arg);
    sh_script_api_push_vec(L, pos);
    lua_pushnumber(L, yaw);
    lua_call(L, 3, 1);
}

static void effects_mark(lua_State *L, int ent_index)
{
    if (lua_getfield(L, LUA_REGISTRYINDEX, REG_EFFECTS) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, REG_EFFECTS);
    }
    lua_pushvalue(L, ent_index);
    lua_pushboolean(L, 1);
    lua_rawset(L, -3);
    lua_pop(L, 1);
}

static int effects_has(lua_State *L, int ent_index)
{
    int has;
    if (lua_getfield(L, LUA_REGISTRYINDEX, REG_EFFECTS) != LUA_TTABLE) { lua_pop(L, 1); return 0; }
    lua_pushvalue(L, ent_index);
    has = lua_rawget(L, -2) == LUA_TBOOLEAN;
    lua_pop(L, 2);
    return has;
}

static int place_effect(lua_State *L, int ent_index, const float pos[3], const float *dir)
{
    const sh_script_engine *e = eng();
    float ax[9], d[3];
    void *ent = sh_script_api_entity(L, ent_index, "play_effect", NULL);
    if (!ent || !e || !e->place) return 0;
    if (dir) {
        memcpy(d, dir, 12);
        if (!normalize(d)) return e->place(ent, pos, NULL);
        dir_axis(d, ax);
        return e->place(ent, pos, ax);
    }
    return e->place(ent, pos, NULL);
}

int sh_script_combat_fx_condition(const char *name)
{
    return CE(fx_condition) && CE(start_fx) ? g_ce.fx_condition(name) : -1;
}

static int fx_condition(lua_State *L, int arg, const char *call)
{
    const char *name = sh_script_api_check_text(L, arg, call, "the effect condition (FX_... of the entity's fx decl)", SH_SCRIPT_TEXT_ANY);
    int v;
    if (!CE(fx_condition)) return -2;
    v = g_ce.fx_condition(name);
    if (v < 0)
        sh_script_refuse(L, "\"%s\" knows no effect condition \"%s\"; use one of the FX_ conditions the entity's fx "
                            "decl lists", call, name);
    return v;
}

/* An actor (an AI, a player) starts and stops its effects by the animation events its clips use. Any other entity
 * (an effect entity made by play_effect(effect, pos) or explode) answers neither event: the engine's own entity call. */
static int fx_by_entity_call(void *ent)
{
    int kind = sh_script_api_kind(ent);
    return kind != SH_SCRIPT_KIND_AI && kind != SH_SCRIPT_KIND_PLAYER;
}

/* One of the mod's Graphics SDK effects (an fx decl written `type effect`): its emitter spawned at a point, or at
 * an entity and bound to it (to one of its joints when named); `options` { colour = {r, g, b} } tints this play
 * through the effect entity's setColor (VK FUN_1416f0240). Skipped with one log line a map near the entity limit.
 * Leaves the effect entity (or nil) on the stack. */
static int g_effect_skipped_logged;

static int play_sdk_effect(lua_State *L, const char *emitter)
{
    const sh_script_engine *e = eng();
    float pos[3], dir[3], axis[9];
    int have_dir = 0, at_entity = luaL_testudata(L, 2, "entity") != NULL, opt = 0, top;
    void *master = NULL;
    const char *joint = NULL;
    if (at_entity) {
        master = sh_script_api_entity(L, 2, "play_effect", NULL);
        if (!master || !e || !e->origin || !e->origin(master, pos)) { lua_pushnil(L); return 1; }
        if (lua_type(L, 3) == LUA_TSTRING) { joint = lua_tostring(L, 3); opt = 4; }
        else opt = 3;
    } else {
        sh_script_api_check_vec(L, 2, "play_effect", "where to show the effect", pos);
        /* a third table is the options when it names one, else the direction */
        if (lua_istable(L, 3) && !lua_rawlen(L, 3) && lua_getfield(L, 3, "x") == LUA_TNIL) { lua_pop(L, 1); opt = 3; }
        else {
            if (lua_istable(L, 3) && !lua_rawlen(L, 3)) lua_pop(L, 1);
            have_dir = sh_script_api_opt_vec(L, 3, "play_effect", "the direction the effect faces", dir);
            opt = 4;
        }
    }
    if (opt > lua_gettop(L)) opt = 0;
    if (!sh_script_api_has_room()) {
        if (!g_effect_skipped_logged) {
            if (sh_script_sdk_runtime_get()->log) sh_script_sdk_runtime_get()->log("Mod scripts: an effect was not played because the game holds nearly all the entities it can; "
                        "effects play again when entities are freed");
            g_effect_skipped_logged = 1;
        }
        lua_pushnil(L);
        return 1;
    }
    sh_script_api_spawn_def(L, emitter, pos, have_dir ? atan2((double)dir[1], (double)dir[0]) * 180.0 / PI : 0.0);
    top = lua_gettop(L);
    if (lua_isnil(L, top)) return 1;
    if (have_dir) place_effect(L, top, pos, dir);
    (void)axis;
    {
        void *fx = sh_script_api_entity(L, top, "play_effect", NULL);
        if (fx && master) {
            sh_script_earg a[4];
            if (joint) {
                a[0] = sh_script_earg_entity(master);
                a[1] = sh_script_earg_text('s', "");
                a[2] = sh_script_earg_text('s', joint);
                a[3] = sh_script_earg_int(0);
                (void)sh_script_api_event(fx, "bindToJoint", a, 4, NULL);
            } else {
                a[0] = sh_script_earg_entity(master);
                (void)sh_script_api_event(fx, "bind", a, 1, NULL);
            }
        }
        if (fx && opt && lua_istable(L, opt)) {
            if (lua_getfield(L, opt, "owner") != LUA_TNIL) {
                void *owner = sh_script_api_entity(L, lua_gettop(L), "play_effect", NULL);
                if (owner && CE(set_effect_owner)) g_ce.set_effect_owner(fx, owner);
            }
            lua_pop(L, 1);
            if (lua_getfield(L, opt, "colour") == LUA_TTABLE) {
                float c[3];
                int k;
                sh_script_earg a[3];
                for (k = 0; k < 3; k++) {
                    lua_rawgeti(L, -1, k + 1);
                    c[k] = lua_isnumber(L, -1) ? (float)lua_tonumber(L, -1) : 1.0f;
                    lua_pop(L, 1);
                }
                for (k = 0; k < 3; k++) a[k] = sh_script_earg_float(c[k]);
                (void)sh_script_api_event(fx, "setColor", a, 3, NULL);
            }
            lua_pop(L, 1);
        }
    }
    lua_settop(L, top);
    effects_mark(L, top);
    return 1;
}

int sh_script_combat_start_owner_fx(void *ent, int condition)
{
    sh_script_earg args[2];
    if (!ent || condition < 0) return 0;
    if (fx_by_entity_call(ent)) return CE(start_fx) && g_ce.start_fx(ent, condition);
    args[0] = sh_script_earg_no_anim();
    args[1] = sh_script_earg_int(condition);
    return sh_script_api_event(ent, "ae_startFX_Networked", args, 2, NULL);
}

/* play_effect(e, condition) or play_effect(effect, pos, [dir], [options]) or play_effect(effect, e, [joint], [options]) */
static int l_fx(lua_State *L)
{
    if (luaL_testudata(L, 1, "entity")) {
        void *ent = sh_script_api_entity(L, 1, "play_effect", NULL);
        int cond = fx_condition(L, 2, "play_effect");
        return bool1(L, sh_script_combat_start_owner_fx(ent, cond));
    } else {
        float pos[3], dir[3];
        int have_dir;
        if (lua_type(L, 1) != LUA_TSTRING)
            sh_script_refuse(L, "\"play_effect\" needs an entity and an effect condition, or the name of one of this mod's "
                                "effect entities and a position; got %s", lua_isnoneornil(L, 1) ? "nothing" : luaL_typename(L, 1));
        {
            /* one of the mod's Graphics SDK effects: its emitter */
            const sh_script_sdk_runtime *rt = sh_script_sdk_runtime_get();
            if (rt->effect_emitter) {
                char *full = sh_textf("mods/%s/%s", sh_script_salt(L), lua_tostring(L, 1)), *em;
                em = full && strncmp(lua_tostring(L, 1), "mods/", 5) ? rt->effect_emitter(full) :
                     (full ? rt->effect_emitter(lua_tostring(L, 1)) : NULL);
                free(full);
                if (em) {
                    int r;
                    lua_pushstring(L, em);
                    free(em);
                    lua_replace(L, 1);
                    r = play_sdk_effect(L, lua_tostring(L, 1));
                    return r;
                }
            }
        }
        if (luaL_testudata(L, 2, "entity")) {
            const sh_script_engine *e = eng();
            void *master = sh_script_api_entity(L, 2, "play_effect", NULL);
            const char *joint = lua_type(L, 3) == LUA_TSTRING ? lua_tostring(L, 3) : NULL;
            void *owner = NULL;
            int opts_idx = lua_type(L, 3) == LUA_TTABLE ? 3 : (lua_type(L, 4) == LUA_TTABLE ? 4 : 0);
            if (opts_idx) {
                lua_getfield(L, opts_idx, "owner");
                if (!lua_isnil(L, -1)) {
                    if (!luaL_testudata(L, -1, "entity")) {
                        lua_pop(L, 1);
                        sh_script_refuse(L, "\"play_effect\" needs options.owner as an entity");
                    }
                    owner = sh_script_api_entity(L, -1, "play_effect", NULL);
                }
                lua_pop(L, 1);
            }
            if (!master || !e || !e->origin || !e->origin(master, pos)) { lua_pushnil(L); return 1; }
            lua_settop(L, 3);
            call_spawn(L, 1, pos, 0.0);
            if (lua_isnil(L, -1)) return 1;
            {
                void *fx = sh_script_api_entity(L, lua_gettop(L), "play_effect", NULL);
                if (fx) {
                    sh_script_earg a[4];
                    if (owner && CE(set_effect_owner)) g_ce.set_effect_owner(fx, owner);
                    if (joint) {
                        a[0] = sh_script_earg_entity(master);
                        a[1] = sh_script_earg_text('s', "");
                        a[2] = sh_script_earg_text('s', joint);
                        a[3] = sh_script_earg_int(0);
                        (void)sh_script_api_event(fx, "bindToJoint", a, 4, NULL);
                    } else {
                        a[0] = sh_script_earg_entity(master);
                        (void)sh_script_api_event(fx, "bind", a, 1, NULL);
                    }
                }
            }
            effects_mark(L, lua_gettop(L));
            return 1;
        }
        sh_script_api_check_vec(L, 2, "play_effect", "where to show the effect", pos);
        {
            void *owner = NULL;
            int opts_idx = 0;
            have_dir = 0;
            if (lua_type(L, 3) == LUA_TTABLE) {
                int looks_like_opts = 0;
                lua_getfield(L, 3, "x");
                if (lua_isnil(L, -1) && lua_rawlen(L, 3) == 0) {
                    lua_getfield(L, 3, "owner");
                    if (!lua_isnil(L, -1)) looks_like_opts = 1;
                    lua_pop(L, 1);
                    if (!looks_like_opts) {
                        lua_getfield(L, 3, "colour");
                        if (!lua_isnil(L, -1)) looks_like_opts = 1;
                        lua_pop(L, 1);
                    }
                }
                lua_pop(L, 1);
                if (looks_like_opts) {
                    opts_idx = 3;
                } else {
                    have_dir = sh_script_api_opt_vec(L, 3, "play_effect", "the direction the effect faces", dir);
                    if (lua_type(L, 4) == LUA_TTABLE) opts_idx = 4;
                }
            } else {
                have_dir = sh_script_api_opt_vec(L, 3, "play_effect", "the direction the effect faces", dir);
                if (lua_type(L, 4) == LUA_TTABLE) opts_idx = 4;
            }
            if (opts_idx) {
                lua_getfield(L, opts_idx, "owner");
                if (!lua_isnil(L, -1)) {
                    if (!luaL_testudata(L, -1, "entity")) {
                        lua_pop(L, 1);
                        sh_script_refuse(L, "\"play_effect\" needs options.owner as an entity");
                    }
                    owner = sh_script_api_entity(L, -1, "play_effect", NULL);
                }
                lua_pop(L, 1);
            }
            lua_settop(L, 3);
            call_spawn(L, 1, pos, have_dir ? atan2((double)dir[1], (double)dir[0]) * 180.0 / PI : 0.0);
            if (lua_isnil(L, -1)) return 1;
            if (owner && CE(set_effect_owner)) {
                void *fx = sh_script_api_entity(L, lua_gettop(L), "play_effect", NULL);
                if (fx) g_ce.set_effect_owner(fx, owner);
            }
            if (have_dir) place_effect(L, lua_gettop(L), pos, dir);
            effects_mark(L, lua_gettop(L));
            return 1;
        }
    }
}

static int l_effect_owned(lua_State *L)
{
    return bool1(L, sh_script_api_entity(L, 1, "is_spawned_effect", NULL) && effects_has(L, 1));
}

/* move_effect(e, pos, [dir]) */
static int l_fx_move(lua_State *L)
{
    float pos[3], dir[3];
    int have_dir;
    sh_script_api_entity(L, 1, "move_effect", NULL);
    sh_script_api_check_vec(L, 2, "move_effect", "where to move the effect", pos);
    have_dir = sh_script_api_opt_vec(L, 3, "move_effect", "the direction the effect faces", dir);
    if (!effects_has(L, 1))
        sh_script_refuse(L, "\"move_effect\" moves an effect made by play_effect(effect, pos); this entity is not one");
    return bool1(L, place_effect(L, 1, pos, have_dir ? dir : NULL));
}

/* stop_effect(e, [condition]) */
static int l_fx_stop(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "stop_effect", NULL);
    if (lua_isnoneornil(L, 2)) {
        if (!effects_has(L, 1))
            sh_script_refuse(L, "\"stop_effect\" without a condition removes an effect made by play_effect(effect, pos); for an "
                                "entity's own effect give the condition it was started with");
        if (!ent) return bool1(L, 0);
        return bool1(L, sh_script_api_post(ent, "remove", NULL, 0));
    } else {
        sh_script_earg a[2];
        int cond = fx_condition(L, 2, "stop_effect");
        if (!ent || cond < 0) return bool1(L, 0);
        if (fx_by_entity_call(ent)) return bool1(L, CE(stop_fx) && g_ce.stop_fx(ent, cond));
        a[0] = sh_script_earg_no_anim();
        a[1] = sh_script_earg_int(cond);
        return bool1(L, sh_script_api_event(ent, "ae_stopFX_Networked", a, 2, NULL));
    }
}

/* end_effects_at_once([effect]): the hard stop rule (script_api_combat.h) for one fx decl of this mod, or for all of
 * them. true when the rule is in place for it. */
static int l_fx_hard_stops(lua_State *L)
{
    const char *name;
    if (lua_isnoneornil(L, 1)) {
        lua_settop(L, 0);
        lua_pushfstring(L, "mods/%s/", sh_script_salt(L));
        name = lua_tostring(L, -1);
    } else {
        name = sh_script_check_name(L, 1, "end_effects_at_once", 0, NULL);
    }
    if (!CE(fx_hard_stops) || !g_ce.fx_hard_stops()) return bool1(L, 0);
    return bool1(L, sh_fx_hard_add(name));
}

/* explode(pos, damage, [effect], [attacker]) */
static int l_explode(lua_State *L)
{
    float pos[3];
    int have = sh_script_api_check_point(L, 1, "explode", "where the explosion is", pos);
    void *decl = check_decl(L, 2, "explode", "damage", "the damage");
    void *attacker;
    if (!lua_isnoneornil(L, 3) && lua_type(L, 3) != LUA_TSTRING)
        sh_script_refuse(L, "\"explode\" needs the effect as the name of one of this mod's entities, got %s",
                         luaL_typename(L, 3));
    attacker = opt_attacker(L, 4, "explode");
    if (!have || !decl || !attacker || !CE(radius_damage)) return nil1(L);
    g_ce.radius_damage(pos, decl, attacker, attacker);
    if (lua_isnoneornil(L, 3)) return nil1(L);
    lua_settop(L, 4);
    call_spawn(L, 3, pos, 0.0);
    if (!lua_isnil(L, -1)) effects_mark(L, lua_gettop(L));
    return 1;
}

/* The joint `name` of `ent` in world space. 1 when the entity has it. */
static int joint_of(void *ent, const char *name, float pos[3], float fwd[3])
{
    sh_script_earg a, r;
    a = sh_script_earg_text('s', name);
    if (!sh_script_api_event(ent, "getJointHandle", &a, 1, &r) || r.type != 'i' || r.i < 0) return 0;
    a = sh_script_earg_int(r.i);
    if (!sh_script_api_event(ent, "getJointPos", &a, 1, &r) || r.type != 'v') return 0;
    memcpy(pos, r.v, 12);
    if (fwd) {
        if (!sh_script_api_event(ent, "getJointAngle", &a, 1, &r) || r.type != 'v') return 0;
        angles_forward(r.v, fwd);
    }
    return 1;
}

/* The point `name` names on `ent` in world space: a tag of the demon's
 * md6Def (its own position and axis, as the engine aims from it) or else a
 * joint. 2 a tag, 1 a joint, 0 neither. */
static int point_of(void *ent, const char *name, float pos[3], float fwd[3])
{
    const sh_script_engine *e = eng();
    float axis[9];
    if (e && e->tag && e->tag(ent, name, pos, axis) == 1) {
        if (fwd) memcpy(fwd, axis, 3 * sizeof(float));   /* the axis' first row: forward */
        return 2;
    }
    return joint_of(ent, name, pos, fwd);
}

/* e:tag(name) -> pos, forward: an md6Def tag or a joint */
static int l_tag(lua_State *L)
{
    float pos[3], fwd[3];
    void *ent = sh_script_api_entity(L, 1, "tag", NULL);
    const char *name = sh_script_api_check_text(L, 2, "tag", "the tag or joint name", SH_SCRIPT_TEXT_ANY);
    if (!ent || !point_of(ent, name, pos, fwd)) return nil1(L);
    sh_script_api_push_vec(L, pos);
    sh_script_api_push_vec(L, fwd);
    return 2;
}

static int l_tag_frame(lua_State *L)
{
    float origin[3], axes[9];
    const sh_script_engine *engine = eng();
    void *ent = sh_script_api_entity(L, 1, "tag_frame", NULL);
    const char *name = sh_script_api_check_text(L, 2, "tag_frame", "the model tag name", SH_SCRIPT_TEXT_ANY);
    if (!ent || !engine || !engine->tag || engine->tag(ent, name, origin, axes) != 1) return nil1(L);
    sh_script_api_push_vec(L, origin);
    for (int i = 0; i < 3; ++i) sh_script_api_push_vec(L, axes + i*3);
    return 4;
}

static void *render_decl(lua_State *L, const char *type, const char *name)
{
    if (!CE(decl)) return NULL;
    void *d = g_ce.decl(type, name);
    if (!d && strncmp(name, "mods/", 5)) {
        char *local = sh_textf("mods/%s/%s", sh_script_salt(L), name);
        if (local) { d = g_ce.decl(type, local); free(local); }
    }
    return d;
}

/* Keep option strings rooted while resolving decls, even with a table __index. */
static const char *render_string(lua_State *L, int opts, const char *key, const char *fallback)
{
    if (!opts || lua_getfield(L, opts, key) == LUA_TNIL) return fallback;
    return sh_script_api_check_text(L, -1, "render", key, SH_SCRIPT_TEXT_ANY);
}

static void ribbon_edges(sh_ribbon_knot *k, const float p[3], const float side[3])
{
    for (int j = 0; j < 3; ++j) {
        k->left[j] = p[j] - side[j] * k->width * .5f;
        k->right[j] = p[j] + side[j] * k->width * .5f;
    }
}

static int ribbon_call(lua_State *L, int beam, int strip)
{
    const char *call = beam ? "draw_beam" : strip ? "draw_ribbon_strip" : "draw_ribbon";
    const sh_script_engine *e = eng();
    void *emitter = beam ? NULL : sh_script_api_entity(L, 1, call, NULL);
    float points[128][3], rgba[4] = {1,1,1,1}, shift[3] = {0};
    sh_ribbon_knot knots[128] = {0};
    sh_render_path path = {0};
    int now, opts = 4, custom = 0;
    size_t count = 2;
    const char *name = beam ? "bfg_beam_arc" : NULL;
    if (!beam) {
        luaL_checktype(L, 2, LUA_TTABLE);
        count = lua_rawlen(L, 2);
        if (count < 2 || count > 128) return sh_script_refuse(L, "%s needs between 2 and 128 points", call);
    }
    path.v[1] = 1;
    if (strip) {
        luaL_checktype(L, 3, LUA_TTABLE);
        path.v[0] = render_at(L, 3, 1);
        path.v[1] = render_at(L, 3, 2);
    } else if (beam && lua_type(L, 3) == LUA_TSTRING) {
        name = sh_script_api_check_text(L, 3, call, "ribbon decl", SH_SCRIPT_TEXT_ANY);
    } else if (!beam && lua_istable(L, 3) && lua_rawlen(L, 3)) {
        render_color(L, 3, rgba);
    } else if (!lua_isnoneornil(L, 3)) opts = 3;
    opts = render_opts(L, opts);
    render_opt_color(L, opts, rgba);
    float width = render_float(L, opts, "width", -1);
    float start = render_float(L, opts, "start_width", width);
    float end = render_float(L, opts, "end_width", width);
    if (start < 0) start = end;
    if (end < 0) end = start;
    float scale = render_float(L, opts, "uv_scale", 1);
    uint32_t frame = 0;
    if (opts) {
        if (lua_getfield(L, opts, "v_range") != LUA_TNIL) {
            luaL_checktype(L, -1, LUA_TTABLE);
            path.v[0] = render_at(L, -1, 1);
            path.v[1] = render_at(L, -1, 2);
            path.uv = 1;
        }
        lua_pop(L, 1);
        if (lua_getfield(L, opts, "flipbook") != LUA_TNIL) {
            luaL_checktype(L, -1, LUA_TTABLE);
            int pair = lua_gettop(L);
            float cell = lua_rawlen(L, pair) ? render_at(L, pair, 1) : render_float(L, pair, "cell", -1);
            float blend = lua_rawlen(L, pair) ? render_at(L, pair, 2) : render_float(L, pair, "blend", 0);
            if (cell < 0 || cell > 255 || cell != floorf(cell) || blend < 0 || blend > 1)
                return sh_script_refuse(L, "%s needs a cell from 0 to 255 and blend from 0 to 1", call);
            frame = sh_ribbon_frame((unsigned)cell, blend);
        }
        lua_pop(L, 1);
        if (lua_getfield(L, opts, "view_offset") != LUA_TNIL) {
            float pivot[3], eye[3];
            luaL_checktype(L, -1, LUA_TTABLE);
            float distance = render_float(L, -1, "distance", 0);
            lua_getfield(L, -1, "origin");
            sh_script_api_check_vec(L, -1, call, "view origin", pivot);
            lua_pop(L, 1);
            if (distance) {
                if (!CE(view_position) || !g_ce.view_position(pivot, eye)) return bool1(L, 0);
                sh_ribbon_view_shift(pivot, eye, distance, shift);
            }
        }
        lua_pop(L, 1);
    }
    name = render_string(L, opts, "decl", render_string(L, opts, "ribbon_decl", name));
    const char *mat = render_string(L, opts, "material", NULL);
    path.uv |= strip || frame || scale != 1;
    for (size_t i = 0; i < count; ++i) {
        sh_ribbon_knot *k = knots + i;
        float t = (float)i / (float)(count - 1);
        k->width = start + (end - start) * t;
        k->u = t;
        k->flipbook = frame;
        memcpy(k->rgba, rgba, sizeof rgba);
        if (beam) lua_pushvalue(L, (int)i + 1);
        else lua_rawgeti(L, 2, (lua_Integer)i + 1);
        int row = lua_gettop(L);
        luaL_checktype(L, row, LUA_TTABLE);
        if (strip) {
            float side[3];
            lua_rawgeti(L, row, 1);
            sh_script_api_check_vec(L, -1, call, "a left edge", k->left);
            lua_rawgeti(L, row, 2);
            sh_script_api_check_vec(L, -1, call, "a right edge", k->right);
            lua_pop(L, 2);
            for (int j = 0; j < 3; ++j) {
                side[j] = k->right[j] - k->left[j];
                points[i][j] = (k->left[j] + k->right[j]) * .5f;
            }
            k->u = render_at(L, row, 3);
            lua_rawgeti(L, row, 4);
            if (!lua_isnil(L, -1)) render_color(L, -1, k->rgba);
            lua_pop(L, 1);
            float original = vlen(side);
            k->width = render_float(L, row, "width", k->width < 0 ? original : k->width);
            if (k->width < 0) return sh_script_refuse(L, "%s needs a non-negative width", call);
            if (original != k->width && normalize(side)) ribbon_edges(k, points[i], side);
        } else {
            int pos = lua_getfield(L, row, "pos") != LUA_TNIL;
            sh_script_api_check_vec(L, pos ? -1 : row, call, "a point", points[i]);
            lua_pop(L, 1);
            if (pos) {
                k->width = render_float(L, row, "width", k->width);
                if (lua_getfield(L, row, "u") != LUA_TNIL) { k->u = render_number(L, -1); path.uv = 1; }
                lua_pop(L, 1);
            }
            custom |= k->width >= 0;
        }
        render_opt_color(L, row, k->rgba);
        k->u *= scale;
        if (!isfinite(k->u)) return sh_script_refuse(L, "%s needs finite texture coordinates", call);
        for (int j = 0; j < 3; ++j) {
            points[i][j] += shift[j];
            k->left[j] += shift[j];
            k->right[j] += shift[j];
        }
        lua_pop(L, 1);
    }
    if ((!beam && !emitter) || !e || !e->game_time_ms || !e->game_time_ms(&now)) return bool1(L, 0);
    if (name && !(path.decl = render_decl(L, "ribbon", name))) return bool1(L, 0);
    if (mat && !(path.material = render_decl(L, "material", mat))) return bool1(L, 0);
    if (custom) {
        /* A native centre-line segment has only one width. Use edge pairs to keep
         * both endpoint widths and a continuous join at each interior knot. */
        float eye[3], side[3], prev[3] = {0};
        if (!CE(view_position) || !g_ce.view_position(points[0], eye)) return bool1(L, 0);
        for (size_t i = 0; i < count; ++i) {
            float d[3], v[3];
            for (int j = 0; j < 3; ++j) {
                d[j] = points[i+1 < count ? i+1 : i][j] - points[i ? i-1 : i][j];
                v[j] = eye[j] - points[i][j];
            }
            side[0] = d[1]*v[2] - d[2]*v[1];
            side[1] = d[2]*v[0] - d[0]*v[2];
            side[2] = d[0]*v[1] - d[1]*v[0];
            if (!normalize(side)) {
                float ax[9];
                if (!normalize(d)) return bool1(L, 0);
                dir_axis(d, ax);
                memcpy(side, ax+3, sizeof side);
            }
            if (prev[0]*side[0]+prev[1]*side[1]+prev[2]*side[2] < 0)
                for (int j = 0; j < 3; ++j) side[j] = -side[j];
            memcpy(prev, side, sizeof prev);
            if (knots[i].width < 0) knots[i].width = i ? knots[i-1].width : 1;
            ribbon_edges(&knots[i], points[i], side);
        }
    }
    if (!path.decl && !path.material && !beam && !custom) {
        if (strip && CE(draw_ribbon_strip)) return bool1(L, g_ce.draw_ribbon_strip(emitter, now, knots, count, path.v));
        if (!strip && !path.uv && CE(draw_ribbon)) {
            int uniform = 1;
            for (size_t i = 0; i < count; ++i) if (memcmp(knots[i].rgba, rgba, sizeof rgba)) uniform = 0;
            if (uniform) return bool1(L, g_ce.draw_ribbon(emitter, now, points, count, rgba));
        }
    }
    path.strip = strip || custom;
    path.count = count;
    path.points = points;
    path.knots = knots;
    return bool1(L, CE(draw_beam) && g_ce.draw_beam(emitter, now, &path));
}

static int l_draw_ribbon(lua_State *L) { return ribbon_call(L, 0, 0); }
static int l_draw_ribbon_strip(lua_State *L) { return ribbon_call(L, 0, 1); }

static int store_ai_twitch(sh_script_handle h, twitch_profile *p, float *weight)
{
    hit_val *v;
    AcquireSRWLockExclusive(&g_rec_lock);
    v = (hit_val *)(p ? rec_put(&g_hits, h) : rec_get(&g_hits, h));
    if (v) {
        if (v->twitch) *weight = v->twitch->base;
        if (p) p->base = *weight;
        free(v->twitch);
        v->twitch = p;
    }
    ReleaseSRWLockExclusive(&g_rec_lock);
    return v != NULL;
}

/* start_fx(entity, condition) / entity:start_fx(condition) -> boolean
 * Works on any alive entity (stock or mod) via virtual idEntity::StartFX (vtable slot 57).
 * Accepts an FX_* condition name string or non-negative integer fxCondition_t id. */
static int fx_condition_arg(lua_State *L, int arg, const char *call)
{
    if (lua_type(L, arg) == LUA_TNUMBER) {
        lua_Integer v = luaL_checkinteger(L, arg);
        if (v < 0 || v >= 1024)
            sh_script_refuse(L, "\"%s\" needs an fx condition id between 0 and 1023", call);
        return (int)v;
    }
    return fx_condition(L, arg, call);
}

static int l_start_fx(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "start_fx", NULL);
    int cond = fx_condition_arg(L, 2, "start_fx");
    return bool1(L, ent && cond >= 0 && CE(start_fx) && g_ce.start_fx(ent, cond));
}

static int l_stop_gore_fx(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "stop_gore_fx", NULL);
    return bool1(L, ent && CE(stop_gore_fx) && g_ce.stop_gore_fx(ent));
}

static int l_stop_fx(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "stop_fx", NULL);
    int cond = fx_condition_arg(L, 2, "stop_fx");
    return bool1(L, ent && cond >= 0 && CE(stop_fx) && g_ce.stop_fx(ent, cond));
}

static int l_draw_beam(lua_State *L) { return ribbon_call(L, 1, 0); }

/* emp_stun(target, [enable [, options]]) / target:emp_stun([enable [, options]]) -> boolean */
static int l_emp_stun(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "emp_stun", NULL);
    int enable = 1, fx = 1;
    if (!lua_isnoneornil(L, 2)) {
        if (!lua_isboolean(L, 2))
            return sh_script_refuse(L, "\"emp_stun\" needs true or false for enable");
        enable = lua_toboolean(L, 2);
    }
    if (!lua_isnoneornil(L, 3)) {
        if (lua_isboolean(L, 3)) {
            fx = lua_toboolean(L, 3);
        } else if (lua_istable(L, 3)) {
            lua_getfield(L, 3, "fx");
            if (!lua_isnil(L, -1)) {
                if (!lua_isboolean(L, -1)) {
                    lua_pop(L, 1);
                    return sh_script_refuse(L, "\"emp_stun\" options.fx needs true or false");
                }
                fx = lua_toboolean(L, -1);
            }
            lua_pop(L, 1);
        } else {
            return sh_script_refuse(L, "\"emp_stun\" options needs a table or boolean");
        }
    }
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_AI || !CE(emp_stun)) return bool1(L, 0);
    return bool1(L, g_ce.emp_stun(ent, enable, fx));
}

typedef char sh_decal_off_mat[(offsetof(sh_script_decal_params, decal_mat) == 0x48) ? 1 : -1];
typedef char sh_decal_off_life[(offsetof(sh_script_decal_params, lifetime_ms) == 0x5C) ? 1 : -1];
typedef char sh_decal_off_depth[(offsetof(sh_script_decal_params, depth) == 0x74) ? 1 : -1];
typedef char sh_decal_off_stamp[(offsetof(sh_script_decal_params, stamped) == 0x7D) ? 1 : -1];
typedef char sh_decal_off_bake[(offsetof(sh_script_decal_params, bake_into_lightmap) == 0x81) ? 1 : -1];

/* set_burn(target, [enable [, options]]) / target:set_burn([enable [, options]]) -> boolean */
static int l_set_burn(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "set_burn", NULL);
    void *attacker = NULL;
    int enable = 1, force_lower = 0;
    float intensity = 0.75f, rate = 0.0f;
    if (!lua_isnoneornil(L, 2)) {
        if (!lua_isboolean(L, 2))
            return sh_script_refuse(L, "\"set_burn\" needs true or false for enable");
        enable = lua_toboolean(L, 2);
    }
    if (!lua_isnoneornil(L, 3)) {
        if (lua_type(L, 3) == LUA_TNUMBER) {
            double v = sh_script_api_check_number(L, 3, "set_burn", "intensity");
            if (v < 0.0 || v > 1.0)
                return sh_script_refuse(L, "\"set_burn\" needs intensity between 0 and 1, got %g", v);
            intensity = (float)v;
        } else if (lua_istable(L, 3)) {
            lua_getfield(L, 3, "intensity");
            if (!lua_isnil(L, -1)) {
                double v = sh_script_api_check_number(L, -1, "set_burn", "options.intensity");
                if (v < 0.0 || v > 1.0) {
                    lua_pop(L, 1);
                    return sh_script_refuse(L, "\"set_burn\" needs options.intensity between 0 and 1, got %g", v);
                }
                intensity = (float)v;
            }
            lua_pop(L, 1);

            lua_getfield(L, 3, "rate");
            if (!lua_isnil(L, -1)) {
                double v = sh_script_api_check_number(L, -1, "set_burn", "options.rate");
                rate = (float)v;
            }
            lua_pop(L, 1);

            lua_getfield(L, 3, "force_lower");
            if (!lua_isnil(L, -1)) {
                if (!lua_isboolean(L, -1)) {
                    lua_pop(L, 1);
                    return sh_script_refuse(L, "\"set_burn\" options.force_lower needs true or false");
                }
                force_lower = lua_toboolean(L, -1);
            }
            lua_pop(L, 1);

            lua_getfield(L, 3, "attacker");
            if (!lua_isnil(L, -1)) {
                if (!luaL_testudata(L, -1, "entity")) {
                    lua_pop(L, 1);
                    return sh_script_refuse(L, "\"set_burn\" options.attacker needs an entity");
                }
                attacker = sh_script_api_entity(L, -1, "set_burn", NULL);
            }
            lua_pop(L, 1);
        } else {
            return sh_script_refuse(L, "\"set_burn\" options needs a table or number");
        }
    }
    if (!ent || sh_script_api_kind(ent) != SH_SCRIPT_KIND_AI || !CE(set_burn)) return bool1(L, 0);
    return bool1(L, g_ce.set_burn(ent, enable, intensity, rate, force_lower, attacker));
}

static void parse_decal_tint(lua_State *L, int tbl, const char *field, float out[4], float default_hdr)
{
    int i;
    if (lua_type(L, tbl) != LUA_TTABLE)
        sh_script_refuse(L, "\"project_decal\" needs %s as {r, g, b [, hdr]}", field);
    for (i = 0; i < 3; i++) {
        lua_rawgeti(L, tbl, i + 1);
        double v = sh_script_api_check_number(L, -1, "project_decal", field);
        lua_pop(L, 1);
        if (v < 0.0 || v > 1.0)
            sh_script_refuse(L, "\"project_decal\" needs %s RGB channels between 0 and 1", field);
        out[i] = (float)v;
    }
    lua_rawgeti(L, tbl, 4);
    if (!lua_isnil(L, -1)) {
        double hdr = sh_script_api_check_number(L, -1, "project_decal", field);
        lua_pop(L, 1);
        if (hdr < 0.0 || hdr > 16.0)
            sh_script_refuse(L, "\"project_decal\" needs %s HDR intensity between 0 and 16", field);
        out[3] = (float)hdr;
    } else {
        lua_pop(L, 1);
        out[3] = default_hdr;
    }
}

/* project_decal(material, pos, normal, [options]) -> success, optional removal token */
static int l_project_decal(lua_State *L)
{
    const char *name = sh_script_api_check_text(L, 1, "project_decal", "the decal material name", SH_SCRIPT_TEXT_ANY);
    float pos[3], normal[3];
    sh_script_decal_params p;
    void *mat = NULL;
    int cull = 0, handle = -1;

    sh_script_api_check_vec(L, 2, "project_decal", "the impact position", pos);
    sh_script_api_check_vec(L, 3, "project_decal", "the surface normal", normal);
    if (!normalize(normal))
        return sh_script_refuse(L, "\"project_decal\" needs a non-zero normal vector");

    memset(&p, 0, sizeof p);
    p.diffuse_tint[0] = 1.0f; p.diffuse_tint[1] = 1.0f; p.diffuse_tint[2] = 1.0f; p.diffuse_tint[3] = 0.0f;
    p.spec_color[0] = 1.0f;   p.spec_color[1] = 1.0f;   p.spec_color[2] = 1.0f;   p.spec_color[3] = 1.0f;
    p.opacity_parms[0] = 1.0f; p.opacity_parms[1] = 1.0f; p.opacity_parms[2] = 1.0f; p.opacity_parms[3] = 1.0f;
    p.size[0] = 32.0f; p.size[1] = 32.0f;
    p.opacity = 1.0f;
    p.normal_blend = -1.0f;
    p.lifetime_ms = 15000;
    p.fade_out_ms = 3000;
    p.fade_in_ms = 0;
    p.emissive_lifetime_ms = 2500;
    p.priority = 100;
    p.depth = 16.0f;
    p.bake_into_lightmap = 1;

    if (!lua_isnoneornil(L, 4)) {
        if (!lua_istable(L, 4))
            return sh_script_refuse(L, "\"project_decal\" needs options as a table");

        lua_getfield(L, 4, "size");
        if (!lua_isnil(L, -1)) {
            if (lua_type(L, -1) == LUA_TNUMBER) {
                double s = sh_script_api_check_number(L, -1, "project_decal", "options.size");
                if (!(s > 0.0)) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs size > 0"); }
                p.size[0] = (float)s; p.size[1] = (float)s;
            } else if (lua_istable(L, -1)) {
                double sx, sy;
                lua_rawgeti(L, -1, 1); sx = sh_script_api_check_number(L, -1, "project_decal", "options.size[1]"); lua_pop(L, 1);
                lua_rawgeti(L, -1, 2); sy = sh_script_api_check_number(L, -1, "project_decal", "options.size[2]"); lua_pop(L, 1);
                if (!(sx > 0.0) || !(sy > 0.0)) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs size > 0"); }
                p.size[0] = (float)sx; p.size[1] = (float)sy;
            } else {
                lua_pop(L, 1);
                return sh_script_refuse(L, "\"project_decal\" needs options.size as a number or {w, h}");
            }
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "depth");
        if (!lua_isnil(L, -1)) {
            double d = sh_script_api_check_number(L, -1, "project_decal", "options.depth");
            if (!(d > 0.0)) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs depth > 0"); }
            if (d > 510.0) d = 510.0;
            p.depth = (float)d;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "angle");
        if (!lua_isnil(L, -1)) {
            double deg = sh_script_api_check_number(L, -1, "project_decal", "options.angle");
            p.angle = (float)(deg * (PI / 180.0));
            p.stamped = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "opacity");
        if (!lua_isnil(L, -1)) {
            double o = sh_script_api_check_number(L, -1, "project_decal", "options.opacity");
            if (o < 0.0 || o > 1.0) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs opacity in 0..1"); }
            p.opacity = (float)o;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "lifetime");
        if (!lua_isnil(L, -1)) {
            double s = sh_script_api_check_number(L, -1, "project_decal", "options.lifetime");
            if (!(s > 0.0)) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs lifetime > 0"); }
            if (s > 120.0) s = 120.0;
            p.lifetime_ms = (int32_t)(s * 1000.0 + 0.5);
            if (p.lifetime_ms < 1) p.lifetime_ms = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "fade_out");
        if (!lua_isnil(L, -1)) {
            double s = sh_script_api_check_number(L, -1, "project_decal", "options.fade_out");
            if (s < 0.0) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs fade_out >= 0"); }
            if (s > 120.0) s = 120.0;
            p.fade_out_ms = (int32_t)(s * 1000.0 + 0.5);
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "fade_in");
        if (!lua_isnil(L, -1)) {
            double s = sh_script_api_check_number(L, -1, "project_decal", "options.fade_in");
            if (s < 0.0) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs fade_in >= 0"); }
            if (s > 120.0) s = 120.0;
            p.fade_in_ms = (int32_t)(s * 1000.0 + 0.5);
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "emissive_lifetime");
        if (!lua_isnil(L, -1)) {
            double s = sh_script_api_check_number(L, -1, "project_decal", "options.emissive_lifetime");
            if (s < 0.0) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" needs emissive_lifetime >= 0"); }
            if (s > 120.0) s = 120.0;
            p.emissive_lifetime_ms = (int32_t)(s * 1000.0 + 0.5);
            p.stamped = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "emissive_tint");
        if (!lua_isnil(L, -1)) {
            parse_decal_tint(L, lua_gettop(L), "options.emissive_tint", p.emissive_tint, 4.0f);
            p.stamped = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "diffuse_tint");
        if (!lua_isnil(L, -1)) {
            parse_decal_tint(L, lua_gettop(L), "options.diffuse_tint", p.diffuse_tint, 1.0f);
            p.stamped = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "priority");
        if (!lua_isnil(L, -1)) {
            lua_Integer pr = luaL_checkinteger(L, -1);
            if (pr < -32768) pr = -32768;
            if (pr > 32767) pr = 32767;
            p.priority = (int16_t)pr;
        }
        lua_pop(L, 1);

        lua_getfield(L, 4, "cull");
        if (!lua_isnil(L, -1)) {
            if (!lua_isboolean(L, -1)) { lua_pop(L, 1); return sh_script_refuse(L, "\"project_decal\" options.cull needs true or false"); }
            cull = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);

        p.flip_h = (uint8_t)render_flag(L, 4, "flip_h", 0);
        p.flip_v = (uint8_t)render_flag(L, 4, "flip_v", 0);
    }

    if (lua_istable(L, 4)) {
        p.normal_blend = render_float(L, 4, "normal_blend", -1);
        p.threshold_blend = render_float(L, 4, "threshold_blend", 0);
        p.bake_into_lightmap = (uint8_t)render_flag(L, 4, "bake_into_lightmap", 1);
        p.stamped = (uint8_t)render_flag(L, 4, "stamped", p.stamped);
        if (lua_getfield(L, 4, "spec_color") != LUA_TNIL) render_color(L, -1, p.spec_color);
        lua_pop(L, 1);
        if (lua_getfield(L, 4, "opacity_parms") != LUA_TNIL) render_color(L, -1, p.opacity_parms);
        lua_pop(L, 1);
    }
    if (p.fade_out_ms > p.lifetime_ms) p.fade_out_ms = p.lifetime_ms;
    if (!CE(decl) || !CE(project_decal)) return nil1(L);
    mat = g_ce.decl("material", name);
    if (!mat && strncmp(name, "mods/", 5) != 0) {
        char *salted = sh_textf("mods/%s/%s", sh_script_salt(L), name);
        if (salted) {
            mat = g_ce.decl("material", salted);
            free(salted);
        }
    }
    if (!mat) return nil1(L);
    p.decal_mat = mat;
    if (!g_ce.project_decal(mat, pos, normal, &p, cull, &handle)) return nil1(L);
    lua_pushboolean(L, 1);
    if (cull || handle < 0) lua_pushnil(L);
    else {
        luaL_getsubtable(L, LUA_REGISTRYINDEX, "sh.render.decals");
        lua_pushboolean(L, 1);
        lua_rawseti(L, -2, handle);
        lua_pop(L, 1);
        lua_pushinteger(L, handle);
    }
    return 2;
}

/* remove_decal(handle) -> boolean */
static int l_remove_decal(lua_State *L)
{
    lua_Integer h = luaL_checkinteger(L, 1);
    if (h < 0 || h > 0x7FFFFFFF) return bool1(L, 0);
    luaL_getsubtable(L, LUA_REGISTRYINDEX, "sh.render.decals");
    if (lua_rawgeti(L, -1, h) != LUA_TBOOLEAN || !CE(remove_decal) || !g_ce.remove_decal((int)h)) return bool1(L, 0);
    lua_pop(L, 1);
    lua_pushnil(L);
    lua_rawseti(L, -2, h);
    return bool1(L, 1);
}

/* ai:can_see_from(other, tag or joint) */
static int l_can_see_from(lua_State *L)
{
    const sh_script_engine *e = eng();
    float from[3], to[3];
    sh_script_handle h = 0;
    sh_script_trace t;
    void *self = sh_script_api_entity(L, 1, "can_see_from", NULL);
    void *other = sh_script_api_entity(L, 2, "can_see_from", &h);
    const char *joint = sh_script_api_check_text(L, 3, "can_see_from", "the tag or joint to look from", SH_SCRIPT_TEXT_ANY);
    int opts = render_opts(L, 4);
    const char *target = render_string(L, opts, "target_tag", NULL);
    float delta[3] = {0,0,target ? 0.f : 40.f};
    uint32_t mask = 0x103085u;
    if (opts) {
        if (lua_getfield(L, opts, "target_offset") != LUA_TNIL) {
            if (lua_istable(L, -1)) sh_script_api_check_vec(L, -1, "can_see_from", "the offset", delta);
            else delta[2] = render_number(L, -1);
        }
        lua_pop(L, 1);
        if (lua_getfield(L, opts, "mask") == LUA_TSTRING) {
            const char *s = lua_tostring(L, -1);
            if (!strcmp(s, "demon")) mask |= 0x20010u;
            else if (!strcmp(s, "all")) mask = UINT32_MAX;
            else if (strcmp(s, "default")) return sh_script_refuse(L, "mask must be default, demon, all or a contents mask");
        } else if (!lua_isnil(L, -1)) {
            lua_Integer m = luaL_checkinteger(L, -1);
            if (m < 0 || m > UINT32_MAX) return sh_script_refuse(L, "mask needs a 32-bit unsigned integer");
            mask = (uint32_t)m;
        }
        lua_pop(L, 1);
    }
    if (!self || !other || !e || !e->trace || !e->spawn_id || !point_of(self, joint, from, NULL)) return nil1(L);
    if (target ? !point_of(other, target, to, NULL) : !e->origin || !e->origin(other, to)) return nil1(L);
    for (int i = 0; i < 3; ++i) to[i] += delta[i];
    uint32_t ignore = e->spawn_id(self);
    if (mask == 0x103085u) {
        if (!e->trace(from, to, ignore, &t)) return nil1(L);
    } else if (mask == (0x103085u | 0x20010u) && e->trace_as_demon) {
        if (!e->trace_as_demon(from, to, ignore, &t)) return nil1(L);
    } else if (!CE(trace_mask) || !g_ce.trace_mask(from, to, ignore, mask, &t)) return nil1(L);
    return bool1(L, !(t.fraction < 1.0f) || t.hit_spawn_id == e->spawn_id(other));
}

/* A launch credited to this mod through its actor or the player's projectile declaration.
 * A missing projectile gets the normal gone answer. */
static void *own_projectile(lua_State *L, int arg, const char *call)
{
    sh_script_handle h = 0;
    void *p = sh_script_api_entity(L, arg, call, &h);
    int mod = -1;
    if (!h || !p) return NULL;
    if (sh_script_combat_launched(sh_script_handle_spawn_id(h), &mod, NULL)) {
        if (mod != sh_script_hooks_mod_find(sh_script_salt(L)))
            sh_script_refuse(L, "\"%s\" cannot control another mod's projectile", call);
        return p;
    }
    sh_script_refuse(L, "\"%s\" needs a projectile launched for this mod by an actor or reported by on.weapon_projectile", call);
    return NULL;
}

static int steer_to(void *p, const float point[3], double speed)
{
    sh_script_earg r, a;
    float pos[3], d[3];
    if (speed <= 0) {
        if (!sh_script_api_event(p, "getLinearVelocity", NULL, 0, &r) || r.type != 'v') return 0;
        speed = vlen(r.v);
        if (!(speed > 0)) return 0;
    }
    origin_of(p, pos);
    d[0] = point[0] - pos[0]; d[1] = point[1] - pos[1]; d[2] = point[2] - pos[2];
    if (!normalize(d)) return 0;
    d[0] *= (float)speed; d[1] *= (float)speed; d[2] *= (float)speed;
    a = sh_script_earg_vec(d);
    return sh_script_api_event(p, "setLinearVelocity", &a, 1, NULL);
}

/* p:steer(target, [speed]) */
static int l_steer(lua_State *L)
{
    float point[3];
    double speed = 0;
    void *p;
    int have = sh_script_api_check_point(L, 2, "steer", "where to fly (an entity or a position)", point);
    if (sh_script_api_opt_number(L, 3, "steer", "the speed", &speed) && !(speed > 0))
        sh_script_refuse(L, "\"steer\" needs a speed above 0, got %g", speed);
    p = own_projectile(L, 1, "steer");
    if (!p) return nil1(L);
    if (!have) return bool1(L, 0);
    return bool1(L, steer_to(p, point, speed));
}

/* p:gravity([units per second squared]): without an argument returns the gravity last set on this projectile
 * (or nil); with a number, the projectile falls at that rate whatever the map's gravity, so a script that solved
 * its arc under its source game's gravity throws it there. The setGravity event (13954591 event 245) takes a
 * vector straight down; 0 lets it fly unpulled. */
static int l_p_gravity(lua_State *L)
{
    sh_script_handle h = 0;
    void *p;
    {
        launch_val *v;
        int has = 0;
        float grav = 0.0f;
        p = own_projectile(L, 1, "gravity");
        if (!p) return nil1(L);
        (void)sh_script_api_entity(L, 1, "gravity", &h);
        AcquireSRWLockShared(&g_rec_lock);
        v = (launch_val *)rec_get(&g_launch, sh_script_handle_spawn_id(h));
        if (v && v->has_gravity) { has = 1; grav = v->gravity; }
        ReleaseSRWLockShared(&g_rec_lock);
        if (!has) return nil1(L);
        lua_pushnumber(L, (lua_Number)grav);
        return 1;
    }
}

static int l_p_set_gravity(lua_State *L)
{
    sh_script_handle h = 0;
    double g;
    float down[3];
    sh_script_earg a;
    void *p;
    int ok;
    g = sh_script_api_check_number(L, 2, "gravity", "the gravity in units per second squared");
    if (!(g >= 0)) sh_script_refuse(L, "\"gravity\" needs a gravity of 0 or more, got %g", g);
    p = own_projectile(L, 1, "gravity");
    if (!p) return bool1(L, 0);
    down[0] = 0; down[1] = 0; down[2] = (float)-g;
    a = sh_script_earg_vec(down);
    ok = sh_script_api_event(p, "setGravity", &a, 1, NULL);
    if (ok) {
        launch_val *v;
        (void)sh_script_api_entity(L, 1, "gravity", &h);
        AcquireSRWLockExclusive(&g_rec_lock);
        v = (launch_val *)rec_get(&g_launch, sh_script_handle_spawn_id(h));
        if (v) { v->has_gravity = 1; v->gravity = (float)g; }
        ReleaseSRWLockExclusive(&g_rec_lock);
    }
    return bool1(L, ok);
}

/* p:explode() */
static int l_p_explode(lua_State *L)
{
    void *p = own_projectile(L, 1, "explode");
    if (!p) return nil1(L);
    if (!CE(explode)) return bool1(L, 0);
    return bool1(L, g_ce.explode(p));
}

/* The axis (rows forward, left, up) of something at `from` heading for `to`; 0 when they coincide. */
static int aim_axis(const float from[3], const float to[3], float ax[9])
{
    float f[3] = { to[0] - from[0], to[1] - from[1], to[2] - from[2] }, l[3], u[3];
    if (!normalize(f)) return 0;
    l[0] = -f[1]; l[1] = f[0]; l[2] = 0;             /* up (0 0 1) x forward */
    if (!normalize(l)) { l[0] = 0; l[1] = 1; l[2] = 0; }
    u[0] = f[1] * l[2] - f[2] * l[1];
    u[1] = f[2] * l[0] - f[0] * l[2];
    u[2] = f[0] * l[1] - f[1] * l[0];
    memcpy(ax, f, sizeof f); memcpy(ax + 3, l, sizeof l); memcpy(ax + 6, u, sizeof u);
    return 1;
}

/* How a launch leaves the tag: toward a target (fire), or with a velocity of
 * its own (launch). */
typedef struct launch_aim {
    void *target;           /* fire at an entity: the engine aims at it */
    const float *point;     /* fire at a position: launched at the demon itself, then steered there */
    const float *velocity;  /* launch: the projectile's exact velocity, units per second */
} launch_aim;

static const char *launch_origin(lua_State *L, const char *call, float pos[3])
{
    if (lua_type(L, 3) != LUA_TTABLE)
        return sh_script_api_check_text(L, 3, call, "the tag or joint to launch from", SH_SCRIPT_TEXT_ANY);
    sh_script_api_check_vec(L, 3, call, "the launch position", pos);
    return NULL;
}

/* The launch ai:fire and ai:launch share. The engine's launch event fires from a joint and takes any other name
 * for the demon's origin (VK 0x14076E780), so for a tag the launch hook hands idProjectile::Launch the tag's place
 * and axis and the projectile and its trail start on the tag. Pushes the projectile, or nil. */
static int launch_from(lua_State *L, const char *call, void *self, sh_script_handle self_h, void *decl,
                       const char *joint, const float origin[3], const launch_aim *how)
{
    const sh_script_engine *e = eng();
    sh_script_earg a[5];
    char name[128];
    uint32_t id;
    int from_tag = 0, started_there = 0;
    float tag_pos[3], tag_axis[9], aim[3];
    if (!sh_script_api_shared_actor(self) || !decl || sh_script_api_spawn_refusal(decl) ||
        !CE(entity_name) || (!how->point && !how->velocity && !how->target)) return nil1(L);
    sh_script_api_check_room(L, call);
    if (!g_ce.entity_name(how->target ? how->target : self, name, sizeof name) || !name[0]) return nil1(L);
    if (!joint) memcpy(tag_pos, origin, sizeof tag_pos);
    if (!joint || (how->velocity ? point_of(self, joint, tag_pos, NULL)
                                 : (e && e->tag && e->tag(self, joint, tag_pos, NULL) == 1))) {
        if (how->velocity) { aim[0] = tag_pos[0] + how->velocity[0]; aim[1] = tag_pos[1] + how->velocity[1]; aim[2] = tag_pos[2] + how->velocity[2]; }
        else if (how->point) memcpy(aim, how->point, sizeof aim);
        else if (!e || !e->bounds_center || !e->bounds_center(how->target, aim)) return nil1(L);
        from_tag = aim_axis(tag_pos, aim, tag_axis);
    }
    if (sh_script_api_kind(self) == SH_SCRIPT_KIND_AI) (void)sh_script_ai_park(self, self_h);
    a[0] = sh_script_earg_no_anim();
    memset(&a[1], 0, sizeof a[1]); a[1].type = 'd'; a[1].p = decl;
    memset(&a[2], 0, sizeof a[2]); a[2].type = '2'; a[2].s = joint ? joint : "origin";
    a[3] = sh_script_earg_text('s', name);
    a[4] = sh_script_earg_int(0);
    fire_begin(self_h, sh_script_hooks_mod_find(sh_script_salt(L)), from_tag ? tag_pos : NULL, from_tag ? tag_axis : NULL);
    if (!sh_script_api_event(self, "ae_launchProjectileAtTarget", a, 5, NULL)) { (void)fire_end(NULL); return nil1(L); }
    id = fire_end(&started_there);
    if (id == SH_SCRIPT_SPAWN_ID_NONE || !e || !e->resolve) return nil1(L);
    {
        void *p = e->resolve(id);
        if (!p) return nil1(L);
        if (!sh_script_api_shared_actor(p)) {
            (void)sh_script_api_post(p, "remove", NULL, 0);
            return nil1(L);
        }
        /* without the launch hook the projectile started at the origin: put it on the tag */
        if (from_tag && !started_there && e->place) (void)e->place(p, tag_pos, tag_axis);
        if (how->velocity) {
            sh_script_earg v = sh_script_earg_vec(how->velocity);
            (void)sh_script_api_event(p, "setLinearVelocity", &v, 1, NULL);
        } else if (from_tag || how->point) {
            steer_to(p, from_tag ? aim : how->point, 0);
        }
        sh_script_api_push_engine_entity(L, p);
    }
    return 1;
}

static int fire_hitscan_from(lua_State *L, void *self, sh_script_handle self_h, const void *decl,
                             const char *joint, const float origin[3], const launch_aim *how,
                             int has_spread, float spread_deg)
{
    const sh_script_engine *e = eng();
    float tag_pos[3], tag_axis[9], aim[3];
    if (!sh_script_api_shared_actor(self) || !decl || sh_script_api_spawn_refusal(decl) ||
        !CE(fire_hitscan) || (!how->point && !how->target)) return nil1(L);
    if (!joint) {
        memcpy(tag_pos, origin, sizeof tag_pos);
    } else if (!point_of(self, joint, tag_pos, NULL)) {
        if (!e || ((!e->bounds_center || !e->bounds_center(self, tag_pos)) &&
                   (!e->origin || !e->origin(self, tag_pos))))
            return nil1(L);
    }
    if (how->point) memcpy(aim, how->point, sizeof aim);
    else if (!e || !e->bounds_center || !e->bounds_center(how->target, aim)) return nil1(L);
    if (!aim_axis(tag_pos, aim, tag_axis)) return nil1(L);
    if (sh_script_api_kind(self) == SH_SCRIPT_KIND_AI) (void)sh_script_ai_park(self, self_h);
    if (!g_ce.fire_hitscan(self, decl, tag_pos, tag_axis, has_spread, spread_deg)) return nil1(L);
    return bool1(L, 1);
}

/* ai:fire(projectile, tag or joint, target, [spread]) -> p or true: toward an entity or a
 * position, at the projectile's own speed or as a native hitscan bullet trace. */
static int l_fire(lua_State *L)
{
    sh_script_handle self_h = 0;
    float point[3], origin[3];
    double spread = 0.0;
    int has_spread;
    launch_aim how = { NULL, NULL, NULL };
    void *self = sh_script_api_entity(L, 1, "fire", &self_h);
    void *decl = check_decl(L, 2, "fire", "projectile", "the projectile");
    const char *joint = launch_origin(L, "fire", origin);
    if (luaL_testudata(L, 4, "entity")) {
        how.target = sh_script_api_entity(L, 4, "fire", NULL);
    } else {
        if (lua_type(L, 4) != LUA_TTABLE)
            sh_script_refuse(L, "\"fire\" needs the target (an entity, or a position with x, y and z), got %s",
                             lua_isnoneornil(L, 4) ? "nothing" : luaL_typename(L, 4));
        sh_script_api_check_vec(L, 4, "fire", "the target", point);
        how.point = point;
    }
    has_spread = sh_script_api_opt_number(L, 5, "fire", "the spread in degrees", &spread);
    if (has_spread && !(spread >= 0.0 && spread <= 180.0))
        sh_script_refuse(L, "\"fire\" needs spread between 0 and 180 degrees, got %g", spread);
    if (self && sh_script_api_kind(self) != SH_SCRIPT_KIND_AI)
        sh_script_refuse(L, "\"fire\" works on demons; this entity is not one");
    if (decl && CE(is_hitscan_proj) && g_ce.is_hitscan_proj(decl))
        return fire_hitscan_from(L, self, self_h, decl, joint, origin, &how, has_spread, (float)spread);
    return launch_from(L, "fire", self, self_h, decl, joint, origin, &how);
}

/* ai:launch(projectile, tag or joint, velocity) -> p: the projectile leaves
 * with exactly that velocity (units per second), so a thrown projectile can
 * fly an arc its script solved. */
static int l_launch(lua_State *L)
{
    sh_script_handle self_h = 0;
    float vel[3], origin[3];
    launch_aim how = { NULL, NULL, NULL };
    void *self = sh_script_api_entity(L, 1, "launch", &self_h);
    void *decl = check_decl(L, 2, "launch", "projectile", "the projectile");
    const char *joint = launch_origin(L, "launch", origin);
    if (lua_type(L, 4) != LUA_TTABLE)
        sh_script_refuse(L, "\"launch\" needs the velocity (x, y and z in units per second), got %s",
                         lua_isnoneornil(L, 4) ? "nothing" : luaL_typename(L, 4));
    sh_script_api_check_vec(L, 4, "launch", "the velocity", vel);
    if (!(vlen(vel) > 0)) sh_script_refuse(L, "\"launch\" needs a velocity that is not zero");
    if (self && sh_script_api_kind(self) != SH_SCRIPT_KIND_AI &&
        sh_script_api_kind(self) != SH_SCRIPT_KIND_PLAYER &&
        sh_script_api_kind(self) != SH_SCRIPT_KIND_DEMON_PLAYER)
        sh_script_refuse(L, "\"launch\" needs a player or demon");
    how.velocity = vel;
    return launch_from(L, "launch", self, self_h, decl, joint, origin, &how);
}

static int l_is_projectile(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "is_projectile", NULL);
    return bool1(L, ent && CE(is_projectile) && g_ce.is_projectile(ent));
}

typedef struct incoming_hit { void *p; double seconds; } incoming_hit;

static int incoming_cmp(const void *a, const void *b)
{
    double x = ((const incoming_hit *)a)->seconds, y = ((const incoming_hit *)b)->seconds;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* Where a ray from `o` along unit `d` enters and leaves a box (center c, axis
 * rows forward, left, up, half sizes h): 1 with both distances, 0 when it
 * misses. */
int sh_script_combat_ray_box(const float o[3], const float d[3], const float c[3], const float ax[9],
                             const float h[3], double *enter, double *leave)
{
    double t0 = -1e30, t1 = 1e30;
    int k;
    for (k = 0; k < 3; k++) {
        const float *u = ax + 3 * k;
        double p = (double)u[0] * (c[0] - o[0]) + (double)u[1] * (c[1] - o[1]) + (double)u[2] * (c[2] - o[2]);
        double s = (double)u[0] * d[0] + (double)u[1] * d[1] + (double)u[2] * d[2];
        if (fabs(s) < 1e-9) {
            if (fabs(p) > h[k]) return 0;   /* parallel to this slab and outside it */
        } else {
            double a = (p - h[k]) / s, b = (p + h[k]) / s, t;
            if (a > b) { t = a; a = b; b = t; }
            if (a > t0) t0 = a;
            if (b < t1) t1 = b;
            if (t0 > t1) return 0;
        }
    }
    *enter = t0;
    *leave = t1;
    return 1;
}

/* e:incoming_projectiles(size) -> { {projectile = p, seconds = t}, ... }, soonest first: projectiles not launched by
 * `e` whose line (velocity less e's) enters a box of `size` on e's origin, turned with it; `seconds` is the distance
 * to the box's center over the relative speed. One already inside or past the box is not incoming. */
static int l_incoming(lua_State *L)
{
    const sh_script_engine *e = eng();
    sh_script_handle self_h = 0, owner;
    float size[3], h[3], c[3], ax[9], ev[3] = { 0, 0, 0 };
    sh_script_earg r;
    incoming_hit *hits = NULL, *grown;
    int n = 0, cap = 0, slots, num, i, buf;
    void *self = sh_script_api_entity(L, 1, "incoming_projectiles", &self_h);
    if (lua_type(L, 2) != LUA_TTABLE)
        sh_script_refuse(L, "\"incoming_projectiles\" needs the box's size (x, y and z in units), got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    sh_script_api_check_vec(L, 2, "incoming_projectiles", "the box's size", size);
    if (!(size[0] > 0 && size[1] > 0 && size[2] > 0))
        sh_script_refuse(L, "\"incoming_projectiles\" needs a box size above 0 on x, y and z");
    lua_pushnil(L);                         /* the hits, as a userdata the collector frees on any exit */
    buf = lua_gettop(L);
    lua_newtable(L);
    if (!self || !e || !e->slots || !e->slot_spawn_id || !e->resolve || !e->origin || !e->axis || !CE(is_projectile))
        return 1;
    if (!e->origin(self, c) || !e->axis(self, ax)) return 1;
    h[0] = size[0] * 0.5f; h[1] = size[1] * 0.5f; h[2] = size[2] * 0.5f;
    for (i = 0; i < 3; i++) c[i] += ax[6 + i] * h[2];   /* the box stands on the origin */
    if (sh_script_api_event(self, "getLinearVelocity", NULL, 0, &r) && r.type == 'v') memcpy(ev, r.v, sizeof ev);
    slots = e->slots();
    for (num = 0; num < slots; num++) {
        uint32_t id = e->slot_spawn_id(num);
        void *p;
        float o[3], d[3];
        double speed, enter, leave, dist;
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        if (!(p = e->resolve(id)) || p == self || sh_script_api_kind(p) != SH_SCRIPT_KIND_OTHER || !g_ce.is_projectile(p))
            continue;
        if (self_h && sh_script_combat_launched(id, NULL, &owner) && owner == self_h) continue;
        if (!e->origin(p, o) || !sh_script_api_event(p, "getLinearVelocity", NULL, 0, &r) || r.type != 'v') continue;
        d[0] = r.v[0] - ev[0]; d[1] = r.v[1] - ev[1]; d[2] = r.v[2] - ev[2];
        speed = vlen(d);
        if (!(speed > 0) || !normalize(d)) continue;
        if (!sh_script_combat_ray_box(o, d, c, ax, h, &enter, &leave) || enter < 0 || leave < 0) continue;
        dist = sqrt(((double)c[0] - o[0]) * (c[0] - o[0]) + ((double)c[1] - o[1]) * (c[1] - o[1]) +
                    ((double)c[2] - o[2]) * (c[2] - o[2]));
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            grown = (incoming_hit *)lua_newuserdatauv(L, (size_t)cap * sizeof *grown, 0);
            if (n) memcpy(grown, hits, (size_t)n * sizeof *grown);
            lua_replace(L, buf);
            hits = grown;
        }
        hits[n].p = p;
        hits[n].seconds = dist / speed;
        n++;
    }
    if (n) qsort(hits, (size_t)n, sizeof hits[0], incoming_cmp);
    for (i = 0; i < n; i++) {
        lua_createtable(L, 0, 2);
        sh_script_api_push_engine_entity(L, hits[i].p);
        lua_setfield(L, -2, "projectile");
        lua_pushnumber(L, hits[i].seconds);
        lua_setfield(L, -2, "seconds");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

#include "script_api_render_combat.gen.h"
#include "script_api_weapon_combat.gen.h"
extern void sh_script_entity_damage_register(void);
#include "script_api_anim_combat.gen.h"
#ifdef SH_SCRIPT_PURE
#define SH_AI_EMBED_COMBAT
#include "../ai/script_api_ai_combat.c"
#endif

void sh_script_combat_register(void)
{
    static int done;
    if (done) return;
    done = 1;
    sh_script_summon_register();
    sh_script_api_add_rows(k_api_render_combat, K_API_RENDER_COMBAT_COUNT);
    sh_script_api_add_rows(k_api_weapon_combat, K_API_WEAPON_COMBAT_COUNT);
    sh_script_entity_damage_register();
    sh_script_api_add_rows(k_api_anim_combat, K_API_ANIM_COMBAT_COUNT);
    sh_ai_combat_register(&g_ce, store_ai_twitch);
}

#ifndef SH_SCRIPT_PURE /* the engine side */

#include "../../../backend_log.h"
#include "../../../feature_health.h"
#include "../../../entity.h"
#include "../../../engine_build.h"
#include "../../../hook.h"
#include "../../script_api_reflect.h"

#define DECL_STATE     0x2Cu       /* bit 0 failed to load, bit 1 not loaded */
#define FX_MAX         1024

typedef void  (*radius_fn)(void *game, const float *origin, void *inflictor, void *attacker, const void *parms,
                           float scale, unsigned char flag, void *ignore);
typedef void  (*explode_fn)(void *projectile, void *ignore, const void *collision);
typedef void *(*type_fn)(void *registry, const char *type);
typedef void *(*find_decl_fn)(void *manager, const char *name, unsigned char make_default);
typedef void  (*ent_fx_fn)(void *entity, int condition, int extra_condition);
typedef void  (*actor_damage_fn)(void *actor, void *inflictor, void *attacker, void *parms, float scale,
                                  const float *dir, void *hit);
typedef void  (*ai_emp_enter_fn)(void *ai, unsigned char enter);
typedef void *(*ai_emp_clear_mem_fn)(void *ai, void *scratch, const void *mem_key);
typedef void *(*ai_emp_exit_fn)(void *ai, void *scratch);
typedef int  *(*decal_add_fn)(void *decal_model, int *out_handle, const sh_script_decal_params *parms,
                              int start_time_ms, const float origin[3], const float normal[3], int16_t joint);
typedef void  (*decal_remove_fn)(void *decal_model, int handle);
typedef void  (*deferred_add_decal_fn)(void *mgr, const sh_script_decal_params *parms, int start_time_ms,
                                       const float origin[3], const float normal[3]);
typedef void  (*fire_add_burning_fn)(void *fire_mgr, void *ent, void *attacker, float intensity,
                                     unsigned char force_lower, float burn_rate, void *burn_decl, void *detonate_decl);
typedef void  (*fire_remove_burning_fn)(void *fire_mgr, void *ent);
typedef void *(*fire_parms_ctor_fn)(void *parms);
typedef void  (*fire_parms_dtor_fn)(void *parms);
typedef unsigned char (*fire_parms_exec_fn)(void *game, void *parms, void *results, void *decal_results);
typedef unsigned char (*resolve_fire_hits_fn)(void *game, void *parms, void *results, void *deferred, void *decal_results);
typedef void  (*managed_ptr_set_fn)(void *mptr, void *ent);
typedef void  (*deferred_fire_dtor_fn)(void *deferred);
typedef void  (*render_tracers_add_fn)(void *tracers_model, const void *tracer_mtr, const float start[3],
                                       const float dir[3], const float end[3], float speed, float length,
                                       float height, unsigned char shorten_near, float min_time,
                                       int lifetime_ms, int fadeout_ms);

static const uint8_t *g_base;
static size_t        g_text_lo, g_text_hi;   /* the image's executable range, RVAs */
static radius_fn     g_radius;
static ent_fx_fn     g_ent_start_fx, g_ent_stop_fx;   /* idEntity StartFX / StopFX */
static actor_damage_fn g_player_damage;               /* idPlayer::Damage */
static actor_damage_fn g_ai_damage;                   /* idAI2's Damage (its vtable slot's function) */
static ai_emp_enter_fn     g_emp_enter;
static ai_emp_clear_mem_fn g_emp_clear_mem;
static ai_emp_exit_fn      g_emp_exit;
static const void *const  *g_emp_mem_key;
static int                 g_fx_plasma_stun = -1;
static int                 g_fx_bfg_stun = -1;
static deferred_add_decal_fn  g_deferred_add_decal;
static fire_add_burning_fn    g_fire_add_burning;
static fire_remove_burning_fn g_fire_remove_burning;
static fire_parms_ctor_fn     g_fire_parms_ctor;
static fire_parms_dtor_fn     g_fire_parms_dtor;
static fire_parms_exec_fn     g_fire_parms_exec;
static resolve_fire_hits_fn   g_resolve_fire_hits;
static managed_ptr_set_fn     g_managed_ptr_set;
static deferred_fire_dtor_fn  g_deferred_fire_dtor;
static render_tracers_add_fn  g_render_tracers_add;
static volatile LONG          g_ai_hitscan_counter;

#define SH_DECAL_RING_MAX 256
static void *g_decal_gm;
static int   g_decal_ring[SH_DECAL_RING_MAX];
static int   g_decal_ring_n;
static int   g_decal_ring_next;

#define SH_BEAM_POOL_MAX 32
typedef struct sh_beam_slot {
    void    *decl;
    void    *gm;
    int      last_ms;
    uint8_t  rib[40];   /* idRibbon2 (0x28 bytes, identical VK & GL) */
} sh_beam_slot;
static sh_beam_slot g_beam_pool[SH_BEAM_POOL_MAX];
static int          g_beam_pool_n;
static const uint8_t *g_decl_anchor;
static void         *g_decl_register;
static type_fn       g_decl_type;
static find_decl_fn  g_decl_find;
static uintptr_t     g_vt_ai;
static void         *g_mask_query;
static const uint8_t *g_fx_table;
static int           g_fx_count;
static char *g_log_last;   /* the last line logged, malloc'd */

static void combat_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!line) return;
    /* the same line again says nothing new */
    if (g_log_last && !strcmp(line, g_log_last)) { free(line); return; }
    backend_log(line);
    free(g_log_last);
    g_log_last = line;
}

static int av_only(DWORD code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void *read_ptr(const void *base, size_t off)
{
    void *p = NULL;
    if (!base) return NULL;
    __try { p = *(void * const *)((const uint8_t *)base + off); }
    __except (av_only(GetExceptionCode())) { p = NULL; }
    return p;
}

static int read_cstr(const char *src, char *out, size_t cap)
{
    size_t i = 0;
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!src) return 0;
    __try {
        for (; i + 1 < cap && src[i]; i++) out[i] = src[i];
        out[i] = 0;
    } __except (av_only(GetExceptionCode())) { out[0] = 0; return 0; }
    return 1;
}

static int in_text(const void *fn)
{
    uintptr_t a = (uintptr_t)fn, b = (uintptr_t)g_base;
    return g_base && a >= b + g_text_lo && a < b + g_text_hi;
}

/* The decl manager of `type` through the registry the product validates for
 * entityDefs (script_api_common.c), or NULL. */
void *sh_script_decl_list(const char *type, void **registry)
{
    int32_t displacement;
    void *r = NULL;
    void **vt;
    void *m = NULL;
    if (!g_decl_anchor || !g_decl_type || !g_decl_find) return NULL;
    __try {
        if (memcmp(g_decl_anchor + 0x10, "\x48\x8b\x0d", 3)) return NULL;
        memcpy(&displacement, g_decl_anchor + 0x13, 4);
        r = *(void **)(g_decl_anchor + 0x17 + displacement);
        if (!r) return NULL;
        vt = *(void ***)r;
        if (!vt || vt[7] != g_decl_register || vt[11] != (void *)g_decl_type) return NULL;
        m = g_decl_type(r, type);
        if (registry) *registry = r;
    } __except (av_only(GetExceptionCode())) { m = NULL; }
    return m;
}

static void *c_decl(const char *type, const char *name)
{
    void *manager = sh_script_decl_list(type, NULL), *decl = NULL;
    uint8_t state = 0xff;
    if (!manager) return NULL;
    __try { decl = g_decl_find(manager, name, 0); } __except (av_only(GetExceptionCode())) { decl = NULL; }
    if (!decl) return NULL;
    __try { state = *((const uint8_t *)decl + DECL_STATE); } __except (av_only(GetExceptionCode())) { state = 0xff; }
    return (state & 3) ? NULL : decl;
}

void *sh_script_combat_decl(const char *type, const char *name)
{
    return g_decl_find ? c_decl(type, name) : NULL;
}

/* The victim's own Damage (vtable slot SH_COMBAT_DAMAGE_VSLOT, the same in every actor class) when it is the
 * player's or idAI2's as this executable has them. Both take (actor, inflictor, attacker, parms, scale, direction,
 * hit); idAI2's body copies hits only from a non-NULL hit (VK 0x1403F8C40), and Damage_Calculate (VK 0x1403FB1D0)
 * gives a NULL hit the engine's own no-location case. 1 when the call returned; whether it landed is the health
 * the caller measures (damage_landed). */
static int c_actor_damage(void *victim, void *decl, void *inflictor, void *attacker, const float dir[3])
{
    const uint8_t *parms = (const uint8_t *)decl + SH_COMBAT_DECL_PARMS;
    void *slot = NULL;
    actor_damage_fn fn;
    float d[3], scale;
    int ok = 0;
    if ((!g_player_damage && !g_ai_damage) || !victim || !decl || !inflictor) return 0;
    __try { slot = (*(void ***)victim)[SH_COMBAT_DAMAGE_VSLOT]; }
    __except (av_only(GetExceptionCode())) { slot = NULL; }
    if (!slot || (slot != (void *)g_player_damage && slot != (void *)g_ai_damage)) return 0;
    fn = (actor_damage_fn)slot;
    /* the call takes the decl's parms, which name their own decl (as radius damage checks) */
    if (read_ptr(parms, SH_COMBAT_PARMS_DECL) != decl) return 0;
    memcpy(d, dir, sizeof d);
    scale = attacker_damage_scale(attacker);
    __try { fn(victim, inflictor, attacker, (void *)parms, scale, d, NULL); ok = 1; }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

int sh_script_combat_resolve_ai_shot_trace(void *victim, void *inflictor, const float *pt, int is_from,
                                           const float dir[3], const void *parms, uint8_t out_trace[0x80])
{
    typedef void *(*query_fn)(void *, uint64_t *, void *, const float *, const float *, void *, const float *,
                              uint32_t, uint32_t, unsigned char, const char *, uint32_t);
    static const float axes[9] = {1,0,0,0,1,0,0,0,1};
    static int hs_checked = 0;
    static uint32_t hs_off = 0x10Cu;
    const sh_script_engine *e = sh_script_api_engine();
    unsigned char *gm = sh_entity_gamemgr();
    uint32_t victim_sid, ignore1, ignore2 = SH_SCRIPT_SPAWN_ID_NONE;
    float d[3], start[3], end[3], vpos[3];
    uint64_t handle = 0, raw[16];
    int attempt;

    if (!gm || !g_mask_query || !victim || !pt || !dir || !out_trace || !e || !e->spawn_id) return 0;
    if (!g_vt_ai || (uintptr_t)read_ptr(victim, 0) != g_vt_ai) return 0;
    if (!hs_checked) {
        const sh_rf_host *host = sh_script_reflect_host();
        sh_rf_field f;
        if (host && sh_rf_find_field(host, "idDamageParms", "headshotAddDamageScale", &f) && f.size == sizeof(float))
            hs_off = (uint32_t)f.offset;
        hs_checked = 1;
    }
    if (parms) {
        float hs_scale = 0.0f;
        __try { hs_scale = *(const float *)((const uint8_t *)parms + hs_off); }
        __except (av_only(GetExceptionCode())) { hs_scale = 0.0f; }
        /* Splash/AOE damage sets headshotAddDamageScale = 0; never route it into head multiplication. */
        if (!(hs_scale > 0.0f)) return 0;
    }
    victim_sid = e->spawn_id(victim);
    if (victim_sid == SH_SCRIPT_SPAWN_ID_NONE || victim_sid == SH_SCRIPT_SPAWN_ID_WORLD) return 0;
    ignore1 = (inflictor && inflictor != victim) ? e->spawn_id(inflictor) : SH_SCRIPT_SPAWN_ID_NONE;

    d[0] = dir[0]; d[1] = dir[1]; d[2] = dir[2];
    if (!normalize(d)) return 0;

    if (is_from) {
        float reach = 256.0f;
        if ((e->bounds_center && e->bounds_center(victim, vpos)) || (e->origin && e->origin(victim, vpos))) {
            float dx = vpos[0] - pt[0], dy = vpos[1] - pt[1], dz = vpos[2] - pt[2];
            reach = (float)sqrt((double)dx * dx + (double)dy * dy + (double)dz * dz) + 160.0f;
        }
        memcpy(start, pt, sizeof start);
        end[0] = pt[0] + d[0] * reach;
        end[1] = pt[1] + d[1] * reach;
        end[2] = pt[2] + d[2] * reach;
    } else {
        start[0] = pt[0] - d[0] * 64.0f;
        start[1] = pt[1] - d[1] * 64.0f;
        start[2] = pt[2] - d[2] * 64.0f;
        end[0] = pt[0] + d[0] * 128.0f;
        end[1] = pt[1] + d[1] * 128.0f;
        end[2] = pt[2] + d[2] * 128.0f;
    }

    /* Point raycast (clip == NULL) against CONTENTS_SHOTCLIP (0x80) tests idAI2 hitTestGroup spheres directly
     * and populates trace.c.type = 4 (CONTACT_HITTESTSPHERE) and trace.c.joint (+0x68). */
    for (attempt = 0; attempt < 2; attempt++) {
        uint32_t hit_sid;
        float frac;
        int32_t ctype;
        int16_t joint;
        handle = 0;
        memset(raw, 0, sizeof raw);
        __try {
            ((query_fn)g_mask_query)(gm + 0xe0878, &handle, raw, start, end, NULL, axes, 0x80u,
                                     ignore1, 0, "script shotclip", ignore2);
        } __except (av_only(GetExceptionCode())) {
            return 0;
        }
        memcpy(&frac, raw, sizeof frac);
        if (!(frac < 1.0f)) return 0;
        memcpy(&hit_sid, (const uint8_t *)raw + SH_COMBAT_TRACE_VICTIM_SID, sizeof hit_sid);
        if (hit_sid == victim_sid) {
            memcpy(&ctype, (const uint8_t *)raw + 0x34u, sizeof ctype);
            memcpy(&joint, (const uint8_t *)raw + 0x68u, sizeof joint);
            if (ctype == 4 && joint >= 0) {
                memcpy(out_trace, raw, 0x80u);
                return 1;
            }
            return 0;
        }
        if (attempt == 0 && hit_sid != SH_SCRIPT_SPAWN_ID_NONE && hit_sid != SH_SCRIPT_SPAWN_ID_WORLD) {
            ignore2 = hit_sid;
            if (!is_from) {
                start[0] = pt[0] - d[0] * 12.0f;
                start[1] = pt[1] - d[1] * 12.0f;
                start[2] = pt[2] - d[2] * 12.0f;
            }
            continue;
        }
        break;
    }
    return 0;
}

/* Extended actor damage: deep-copied by value inside idAI2::Damage (FUN_140373ae0) and idPlayer::Damage
 * (FUN_140365ff0), so applying per-hit overrides to a stack copy of idDamageParms never mutates the live decl. */
static int c_actor_damage_ex(void *victim, void *decl, void *inflictor, void *attacker,
                             const float dir[3], const sh_script_damage_hit *hit)
{
    const uint8_t *orig_parms = (const uint8_t *)decl + SH_COMBAT_DECL_PARMS;
    uint8_t local_parms[SH_COMBAT_PARMS_SIZE];
    void *slot = NULL;
    actor_damage_fn fn;
    float d[3], scale;
    int ok = 0;
    if (!hit) return c_actor_damage(victim, decl, inflictor, attacker, dir);
    if ((!g_player_damage && !g_ai_damage) || !victim || !decl || !inflictor) return 0;
    __try { slot = (*(void ***)victim)[SH_COMBAT_DAMAGE_VSLOT]; }
    __except (av_only(GetExceptionCode())) { slot = NULL; }
    if (!slot || (slot != (void *)g_player_damage && slot != (void *)g_ai_damage)) return 0;
    fn = (actor_damage_fn)slot;
    if (read_ptr(orig_parms, SH_COMBAT_PARMS_DECL) != decl) return 0;
    __try { memcpy(local_parms, orig_parms, sizeof local_parms); ok = 1; }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    if (!ok) return 0;
    if (hit->has_amount) {
        memcpy(local_parms + SH_COMBAT_PARMS_MIN_DMG, &hit->amount, sizeof(float));
        memcpy(local_parms + SH_COMBAT_PARMS_MAX_DMG, &hit->amount, sizeof(float));
    }
    if (hit->has_gore) {
        memcpy(local_parms + SH_COMBAT_PARMS_GORE, &hit->gore_decl, sizeof(void *));
    }
    if (hit->has_impulse) {
        int32_t kb = (int32_t)hit->impulse;
        memcpy(local_parms + SH_COMBAT_PARMS_KNOCKBACK, &kb, sizeof kb);
        memcpy(local_parms + SH_COMBAT_PARMS_RAGDOLL, &hit->impulse, sizeof(float));
    }
    if (hit->has_falter) {
        uint8_t causes_pain = hit->falter_scale > 0.0f ? 1 : 0;
        local_parms[SH_COMBAT_PARMS_PAIN] = causes_pain;
        memcpy(local_parms + SH_COMBAT_PARMS_STIMULUS, &hit->falter_scale, sizeof(float));
    }
    if (hit->has_force_gib) {
        local_parms[SH_COMBAT_PARMS_FORCE_GIB] = hit->force_gib ? 1 : 0;
    }
    if (hit->threat_base_decl) {
        memcpy(local_parms + SH_COMBAT_PARMS_DECL, &hit->threat_base_decl, sizeof(void *));
    }
    memcpy(d, dir, sizeof d);
    scale = attacker_damage_scale(attacker) * (hit->scale >= 0.0f ? hit->scale : 1.0f);
    {
        uint8_t shot_trace[0x80];
        void *trace_ptr = NULL;
        if (slot == (void *)g_ai_damage && (hit->has_point || hit->has_from)) {
            if (sh_script_combat_resolve_ai_shot_trace(victim, inflictor,
                                                       hit->has_point ? hit->point : hit->from,
                                                       hit->has_point ? 0 : 1, d, local_parms, shot_trace))
                trace_ptr = shot_trace;
        }
        ok = 0;
        __try { fn(victim, inflictor, attacker, (void *)local_parms, scale, d, trace_ptr); ok = 1; }
        __except (av_only(GetExceptionCode())) { ok = 0; }
    }
    return ok;
}

static int c_radius_damage(const float pos[3], void *decl, void *inflictor, void *attacker)
{
    void *gm = sh_entity_gamemgr();
    const uint8_t *parms = (const uint8_t *)decl + SH_COMBAT_DECL_PARMS;
    float scale;
    int ok = 0;
    if (!gm || !g_radius || !decl) return 0;
    /* a damage decl's parms name their own decl (the copies the damage code
     * makes keep it at parms + 0x618) */
    if (read_ptr(parms, SH_COMBAT_PARMS_DECL) != decl) {
        combat_log("Mod scripts: a damage decl is not laid out as this version of Snapmap+ expects, so radius damage "
                   "from scripts is not applied.");
        return 0;
    }
    scale = attacker_damage_scale(attacker);
    __try { g_radius(gm, pos, inflictor, attacker, parms, scale, 1, NULL); ok = 1; }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int c_explode(void *p)
{
    void **vt = (void **)read_ptr(p, 0);
    explode_fn fn = vt ? (explode_fn)read_ptr(vt, SH_COMBAT_PROJ_EXPLODE) : NULL;
    int ok = 0;
    if (!fn || !in_text((const void *)fn)) return 0;
    __try { fn(p, p, NULL); ok = 1; } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* The entity is an idProjectile, by the game's own type information (every
 * projectile class descends from it). */
static int c_is_projectile(void *ent)
{
    const char *cls = ent ? sh_script_reflect_class_of(ent) : NULL;
    return cls && sh_script_reflect_is_a(cls, "idProjectile");
}

static int emit_path(unsigned char *manager, int ms, const sh_render_path *path)
{
    typedef void (*release_fn)(void *);
    typedef void (*begin_fn)(void *, int, const float *);
    typedef void (*edges_fn)(void *, int, const float *, const float *, const float *, const float *, const float *);
    static const float identity[9] = {1,0,0,0,1,0,0,0,1}, zero[3] = {0};
    uint32_t release = SH_RVA(0x1717c30,0x1718690), begin = SH_RVA(0x1717bd0,0x1718630);
    uint32_t add = SH_RVA(0x1717c70,0x17186d0), edges = SH_RVA(0x1816e00,0x1817bd0);
    uint32_t build = SH_RVA(0x1717c40,0x17186a0);
    void *model = read_ptr(manager, 16);
    if (!release || !begin || !add || !edges || !build || !model || !read_ptr(manager, 8) || !read_ptr(manager, 24))
        return 0;
    int before = sh_ribbon_beam_count(model);
    if (before < 0 || before >= 64) return 0;
    ((release_fn)(g_base + release))(manager);
    ((begin_fn)(g_base + begin))(manager, ms, path->strip ? path->knots[path->count-1].left : path->points[path->count-1]);
    void *instance = read_ptr(manager, 0);
    if (!instance) return 0;
    /* The native mesh builder walks the newest knot first. */
    for (size_t i = path->count; i-- > 0;) {
        const sh_ribbon_knot *k = path->knots + i;
        if (path->strip) ((edges_fn)(g_base + edges))(instance, ms, k->left, k->right, identity, zero, k->rgba);
        else sh_ribbon_submit_points(manager, instance, ms, path->points+i, 1, identity, zero, k->rgba,
                                     (sh_ribbon_add_point_fn)(g_base + add));
    }
    ((begin_fn)(g_base + build))(manager, ms, identity);
    if (sh_ribbon_segment_count(model, before) <= 0) return 0;
    /* Both builders store the material on the new beam, after its inline
     * segment array. Never change the shared ribbon declaration. */
    if (path->material) {
        unsigned char *list = read_ptr(model, 0xe90);
        *(void **)(list + (size_t)before * 0x3a28 + 0x3a18) = path->material;
    }
    return !path->uv || sh_ribbon_strip_uv(model, before, path->knots, path->count, path->v);
}

static int c_trace_mask(const float *a, const float *b, uint32_t ignore, uint32_t mask, sh_script_trace *t)
{
    typedef void *(*query_fn)(void *, uint64_t *, void *, const float *, const float *, void *, const float *,
                              uint32_t, uint32_t, unsigned char, const char *, uint32_t);
    static const float axes[9] = {1,0,0,0,1,0,0,0,1};
    uint64_t handle = 0, result[16] = {0};
    unsigned char *gm = sh_entity_gamemgr();
    if (!gm || !g_mask_query) return 0;
    __try {
        ((query_fn)g_mask_query)(gm + 0xe0878, &handle, result, a, b, NULL, axes, mask, ignore, 0,
                                 "script sight", SH_SCRIPT_SPAWN_ID_NONE);
    } __except (av_only(GetExceptionCode())) { return 0; }
    memcpy(&t->fraction, result, 4);
    memcpy(t->end, (char *)result + 4, 12);
    memcpy(t->normal, (char *)result + 0x44, 12);
    memcpy(&t->hit_spawn_id, (char *)result + 0x6c, 4);
    return 1;
}

static int c_pain_reaction(void *ai)
{
    int r = -1;
    if (!ai || !g_vt_ai || (uintptr_t)read_ptr(ai, 0) != g_vt_ai) return -1;
    __try { r = *(const int *)((const uint8_t *)ai + SH_COMBAT_AI_PAIN); } __except (av_only(GetExceptionCode())) { r = -1; }
    return r;
}

static float *c_twitch_weight(void *ai)
{
    const sh_rf_host *host = sh_script_reflect_host();
    sh_rf_loc slot = {0};
    char err[128];
    float *weight = NULL;
    if (!ai || !g_vt_ai || (uintptr_t)read_ptr(ai, 0) != g_vt_ai || !host) return NULL;
    if (sh_rf_resolve(host, ai, "idAI2", "aiVolatile.animation.painAnimator", &slot, err, sizeof err)) {
        /* The native pain animator copies its maximum weight into the new blend when a twitch starts. */
        if (slot.size == 248) weight = (float *)(slot.addr + 0x98);
        sh_rf_loc_free(&slot);
    }
    return weight;
}

static int c_entity_name(void *ent, char *out, size_t cap)
{
    return read_cstr((const char *)read_ptr(ent, SH_COMBAT_ENT_NAME), out, cap) && out[0];
}

static int c_fx_condition(const char *name)
{
    int i;
    if (!g_fx_table || !name) return -1;
    for (i = 0; i < g_fx_count; i++) {
        const uint8_t *row = g_fx_table + (size_t)i * 0x18;
        char n[96], v[16];
        if (!read_cstr((const char *)read_ptr(row, 0), n, sizeof n)) continue;
        if (_stricmp(n, name)) continue;
        if (!read_cstr((const char *)read_ptr(row, 8), v, sizeof v) || !v[0]) return -1;
        return atoi(v);
    }
    return -1;
}

static void *c_world(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    return e && e->resolve ? e->resolve(SH_SCRIPT_SPAWN_ID_WORLD) : NULL;
}

static int c_start_fx(void *ent, int condition)
{
    int ok = 0;
    if (!ent || condition < 0) return 0;
    __try {
        void **vt = *(void ***)ent;
        ent_fx_fn fn = (vt && in_text(vt[57])) ? (ent_fx_fn)vt[57] : g_ent_start_fx;
        if (fn) {
            fn(ent, condition, 0);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int c_stop_fx(void *ent, int condition)
{
    int ok = 0;
    if (!ent || condition < 0) return 0;
    __try {
        void **vt = *(void ***)ent;
        ent_fx_fn fn = (vt && in_text(vt[58])) ? (ent_fx_fn)vt[58] : g_ent_stop_fx;
        if (fn) {
            fn(ent, condition, 0);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* A wound's spray runs on idGoreComponent.fxManager, independent of
 * idEntity.fxManager. In particular a cut must not stop the body's fade. */
typedef void (*fx_stop_all_fn)(void *manager, int time_ms, int immediate);
static fx_stop_all_fn g_fx_stop_all;

static int c_stop_gore_fx(void *ent)
{
    const sh_rf_host *host = sh_script_reflect_host();
    const sh_script_engine *e = sh_script_api_engine();
    const char *cls = ent ? sh_script_reflect_class_of(ent) : NULL;
    sh_rf_loc slot = {0};
    char err[128];
    int now, ok = 0;
    if (!host || !cls || !g_fx_stop_all || !e || !e->game_time_ms || !e->game_time_ms(&now)) return 0;
    if (!sh_rf_resolve(host, ent, cls, "goreComponent.fxManager", &slot, err, sizeof err)) return 0;
    if (slot.addr && !strcmp(slot.type, "idFXManager")) {
        __try {
            g_fx_stop_all((void *)slot.addr, now, 1);
            ok = 1;
        } __except (av_only(GetExceptionCode())) { ok = 0; }
    }
    sh_rf_loc_free(&slot);
    return ok;
}

static void c_beam_reset(void)
{
    typedef void (*shutdown_fn)(void *);
    uint32_t shut_rva = SH_RVA(0x17172E0u, 0x1717D40u);
    int i;
    if (g_base && shut_rva) {
        shutdown_fn shut = (shutdown_fn)(g_base + shut_rva);
        for (i = 0; i < g_beam_pool_n; i++) {
            __try { shut(g_beam_pool[i].rib); } __except (av_only(GetExceptionCode())) {}
        }
    }
    memset(g_beam_pool, 0, sizeof g_beam_pool);
    g_beam_pool_n = 0;
}

static int c_draw_beam(void *emitter, int time_ms, const sh_render_path *path)
{
    void *decl = path->decl;
    typedef void (*init_fn)(void *, void *, void *, void *);
    typedef void (*shutdown_fn)(void *);
    uint32_t init_rva    = SH_RVA(0x1717900u, 0x1718360u);
    uint32_t shut_rva    = SH_RVA(0x17172E0u, 0x1717D40u);
    void *gm = sh_entity_gamemgr();
    void *render_model = NULL, *model_mgr = NULL;
    sh_beam_slot *slot = NULL;
    int i, ok = 0;
    if (!g_base || !gm || !init_rva || !shut_rva) return 0;
    if (!decl) {
        const char *cls = emitter ? sh_script_reflect_class_of(emitter) : NULL;
        if (!cls || strcmp(cls, "idRibbonEmitter")) return 0;
        __try { return emit_path((unsigned char *)emitter + 0x1140, time_ms, path); }
        __except (av_only(GetExceptionCode())) { return 0; }
    }
    /* If the game manager pointer changed across a map transition, discard stale idRibbon2 handles. */
    if (g_beam_pool_n > 0 && g_beam_pool[0].gm != gm) {
        memset(g_beam_pool, 0, sizeof g_beam_pool);
        g_beam_pool_n = 0;
    }
    __try {
        render_model = read_ptr(gm, 0xB4C38u);
        model_mgr = (uint8_t *)gm + 0xB9A70u;
        if (!render_model) return 0;
        /* Pick a slot matching decl that has not yet been used this frame so multiple beams
         * of the same decl can coexist in one frame without clobbering each other. */
        for (i = 0; i < g_beam_pool_n; i++) {
            if (g_beam_pool[i].decl == decl && g_beam_pool[i].last_ms != time_ms) {
                slot = &g_beam_pool[i];
                break;
            }
        }
        if (!slot && g_beam_pool_n < SH_BEAM_POOL_MAX) {
            slot = &g_beam_pool[g_beam_pool_n++];
            memset(slot, 0, sizeof *slot);
            slot->decl = decl;
            slot->gm = gm;
            slot->last_ms = -1;
            ((init_fn)(g_base + init_rva))(slot->rib, decl, render_model, model_mgr);
        }
        if (!slot) {
            /* Pool full: recycle the oldest slot (re-initializing if its decl differs). */
            sh_beam_slot *oldest = &g_beam_pool[0];
            for (i = 1; i < g_beam_pool_n; i++) {
                if (g_beam_pool[i].last_ms < oldest->last_ms) oldest = &g_beam_pool[i];
            }
            slot = oldest;
            if (slot->decl != decl) {
                if (shut_rva) ((shutdown_fn)(g_base + shut_rva))(slot->rib);
                memset(slot, 0, sizeof *slot);
                slot->decl = decl;
                slot->gm = gm;
                ((init_fn)(g_base + init_rva))(slot->rib, decl, render_model, model_mgr);
            }
        }
        if (!read_ptr(slot->rib, 8) || !read_ptr(slot->rib, 16)) return 0;
        slot->last_ms = time_ms;
        ok = emit_path(slot->rib, time_ms, path);
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int c_emp_stun(void *ai, int enable, int fx)
{
    typedef unsigned char (*is_dead_fn)(void *);
    int ok = 0;
    if (!ai || !g_emp_enter) return 0;
    __try {
        void **vt = *(void ***)ai;
        is_dead_fn is_dead = vt ? (is_dead_fn)vt[SH_COMBAT_ACTOR_IS_DEAD / sizeof(void *)] : NULL;
        unsigned char dead = is_dead ? is_dead(ai) : 0;
        if (enable) {
            int pain = *(const int *)((const uint8_t *)ai + SH_COMBAT_AI_PAIN);
            if (dead) return 0;
            if (fx) {
                if (g_fx_plasma_stun >= 0) c_start_fx(ai, g_fx_plasma_stun);
                if (g_fx_bfg_stun >= 0) c_start_fx(ai, g_fx_bfg_stun);
            }
            /* Match idProjectile_BfgArc: preserve active glory-kill stagger instead of overriding it. */
            if (pain == 9 || pain == 10) {
                *(int *)((uint8_t *)ai + 0x50A4) += 1500;
                *(int *)((uint8_t *)ai + 0x50A8) += 1500;
            } else {
                *((uint8_t *)ai + 0x2A9F4) = 1;
                g_emp_enter(ai, 1);
            }
            ok = 1;
        } else {
            uint64_t tmp1 = 0, tmp2 = 0;
            if (g_fx_plasma_stun >= 0) c_stop_fx(ai, g_fx_plasma_stun);
            if (g_fx_bfg_stun >= 0) c_stop_fx(ai, g_fx_bfg_stun);
            *((uint8_t *)ai + 0x2A9F4) = 0;
            if (g_emp_clear_mem && g_emp_mem_key) g_emp_clear_mem(ai, &tmp1, *g_emp_mem_key);
            if (!dead && g_emp_exit) g_emp_exit(ai, &tmp2);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static void *world_decal_model(void *gm)
{
    typedef void *(*get_rw_fn)(void *);
    typedef void *(*get_dm_fn)(void *);
    void **gvt, **rvt, *rw, *dm;
    if (!gm) return NULL;
    gvt = *(void ***)gm;
    if (!gvt || !in_text(gvt[9])) return NULL;
    rw = ((get_rw_fn)gvt[9])(gm);
    if (!rw) return NULL;
    rvt = *(void ***)rw;
    if (!rvt || !in_text(rvt[25])) return NULL;
    dm = ((get_dm_fn)rvt[25])(rw);
    return dm;
}

static int game_time_ms_direct(void *gm)
{
    typedef int (*get_time_fn)(void *, int);
    void **gvt;
    if (!gm) return 0;
    gvt = *(void ***)gm;
    if (!gvt || !in_text(gvt[68])) return 0;
    return ((get_time_fn)gvt[68])(gm, 1);
}

static void c_decal_reset(void)
{
    void *gm = sh_entity_gamemgr();
    int i;
    if (gm && gm == g_decal_gm && g_decal_ring_n > 0) {
        __try {
            void *dm = world_decal_model(gm);
            void **dvt = dm ? *(void ***)dm : NULL;
            decal_remove_fn rem = (dvt && in_text(dvt[9])) ? (decal_remove_fn)dvt[9] : NULL;
            if (rem) {
                for (i = 0; i < g_decal_ring_n; i++) {
                    if (g_decal_ring[i] >= 0) rem(dm, g_decal_ring[i]);
                }
            }
        } __except (av_only(GetExceptionCode())) { }
    }
    g_decal_gm = NULL;
    g_decal_ring_n = 0;
    g_decal_ring_next = 0;
}

static int c_remove_decal(int handle)
{
    void *gm = sh_entity_gamemgr();
    int i, ok = 0;
    if (!gm || handle < 0) return 0;
    __try {
        void *dm = world_decal_model(gm);
        void **dvt = dm ? *(void ***)dm : NULL;
        decal_remove_fn rem = (dvt && in_text(dvt[9])) ? (decal_remove_fn)dvt[9] : NULL;
        if (rem) {
            rem(dm, handle);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    if (ok && gm == g_decal_gm) {
        for (i = 0; i < g_decal_ring_n; i++) {
            if (g_decal_ring[i] == handle) g_decal_ring[i] = -1;
        }
    }
    return ok;
}

static int c_project_decal(const void *material, const float pos[3], const float normal[3],
                           const sh_script_decal_params *parms, int cull, int *out_handle)
{
    void *gm = sh_entity_gamemgr();
    sh_script_decal_params local_p;
    int ok = 0, handle = -1;
    if (!gm || !material || !pos || !normal || !parms) return 0;
    local_p = *parms;
    local_p.decal_mat = material;
    if (!local_p.persistent && local_p.lifetime_ms > SH_COMBAT_DECAL_MAX_LIFE_MS)
        local_p.lifetime_ms = SH_COMBAT_DECAL_MAX_LIFE_MS;
    if (local_p.lifetime_ms < 1) local_p.lifetime_ms = 1;
    __try {
        /* Validate image-atlas decal bit (material + 0x68, bit 0x20) to avoid engine Error3. */
        uint8_t flags = *((const uint8_t *)material + SH_COMBAT_MAT_DECAL_FLAGS);
        int now_ms;
        if (!(flags & SH_COMBAT_MAT_ATLAS_BIT)) return 0;
        now_ms = game_time_ms_direct(gm);
        if (cull && g_deferred_add_decal) {
            g_deferred_add_decal((uint8_t *)gm + SH_COMBAT_GM_DEFERRED_DECAL, &local_p, now_ms, pos, normal);
            ok = 1;
        } else {
            void *dm = world_decal_model(gm);
            void **dvt = dm ? *(void ***)dm : NULL;
            decal_add_fn add = (dvt && in_text(dvt[8])) ? (decal_add_fn)dvt[8] : NULL;
            if (add) {
                add(dm, &handle, &local_p, now_ms, pos, normal, (int16_t)-1);
                if (handle >= 0) {
                    if (g_decal_gm != gm) {
                        g_decal_gm = gm;
                        g_decal_ring_n = 0;
                        g_decal_ring_next = 0;
                    }
                    if (g_decal_ring_n < SH_DECAL_RING_MAX) {
                        g_decal_ring[g_decal_ring_n++] = handle;
                    } else {
                        g_decal_ring[g_decal_ring_next] = handle;
                        g_decal_ring_next = (g_decal_ring_next + 1) % SH_DECAL_RING_MAX;
                    }
                    if (out_handle) *out_handle = handle;
                    ok = 1;
                }
            }
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int c_set_burn(void *ai, int enable, float intensity, float rate, int force_lower, void *attacker)
{
    typedef unsigned char (*is_dead_fn)(void *);
    typedef void *(*get_burn_decl_fn)(void *);
    void *gm = sh_entity_gamemgr();
    int ok = 0;
    if (!gm || !ai) return 0;
    __try {
        void *fire_mgr = (uint8_t *)gm + SH_COMBAT_GM_FIRE_MGR;
        if (enable) {
            void **vt = *(void ***)ai;
            is_dead_fn is_dead = (vt && in_text(vt[SH_COMBAT_ACTOR_IS_DEAD / sizeof(void *)]))
                                 ? (is_dead_fn)vt[SH_COMBAT_ACTOR_IS_DEAD / sizeof(void *)] : NULL;
            get_burn_decl_fn get_burn = (vt && in_text(vt[65])) ? (get_burn_decl_fn)vt[65] : NULL;
            void *burn_decl;
            if (!g_fire_add_burning) return 0;
            if (is_dead && is_dead(ai)) return 0;
            burn_decl = get_burn ? get_burn(ai) : NULL;
            g_fire_add_burning(fire_mgr, ai, attacker, intensity, (unsigned char)(force_lower != 0),
                               rate, burn_decl, NULL);
            ok = 1;
        } else {
            if (!g_fire_remove_burning) return 0;
            g_fire_remove_burning(fire_mgr, ai);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int c_set_effect_owner(void *fx_ent, void *owner)
{
    typedef void (*set_parent_fn)(void *, void *);
    const char *cls;
    int ok = 0;
    if (!fx_ent) return 0;
    cls = sh_script_reflect_class_of(fx_ent);
    if (!cls || !sh_script_reflect_is_a(cls, "idEntityFx")) return 0;
    __try {
        void **vt = *(void ***)fx_ent;
        set_parent_fn fn = (vt && in_text(vt[69])) ? (set_parent_fn)vt[69] : NULL;
        if (fn) {
            fn(fx_ent, owner);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int c_is_hitscan_proj(const void *decl)
{
    int is_hs = 0;
    if (!decl) return 0;
    __try {
        is_hs = *((const uint8_t *)decl + SH_COMBAT_DECL_PROJ_HITSCAN) != 0;
    } __except (av_only(GetExceptionCode())) { is_hs = 0; }
    return is_hs;
}

static uint32_t hitscan_rng_step(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void perturb_cone_axis(const float base_axis[9], float spread_deg, int pellet, int n_pellets,
                              uint32_t *rng, float out_axis[9])
{
    double u1, u2, cos_max, cos_theta, sin_theta, phi;
    float ray[3];
    if (!(spread_deg > 0.0f)) {
        memcpy(out_axis, base_axis, 9 * sizeof(float));
        return;
    }
    if (spread_deg > 180.0f) spread_deg = 180.0f;
    u1 = (double)(hitscan_rng_step(rng) & 0xFFFFFFu) / 16777216.0;
    u2 = (double)(hitscan_rng_step(rng) & 0xFFFFFFu) / 16777216.0;
    if (n_pellets > 1) {
        u1 = ((double)pellet + u1) / (double)n_pellets;
        u2 = ((double)pellet * 0.6180339887498949) + (u2 / (double)n_pellets);
        u2 -= floor(u2);
    }
    cos_max = cos((double)spread_deg * (PI / 180.0));
    cos_theta = 1.0 - u1 * (1.0 - cos_max);
    sin_theta = sqrt(fmax(0.0, 1.0 - cos_theta * cos_theta));
    phi = 2.0 * PI * u2;
    for (int j = 0; j < 3; j++) {
        ray[j] = (float)((double)base_axis[j] * cos_theta +
                         sin_theta * (cos(phi) * (double)base_axis[3 + j] +
                                      sin(phi) * (double)base_axis[6 + j]));
    }
    if (!normalize(ray)) {
        memcpy(out_axis, base_axis, 9 * sizeof(float));
        return;
    }
    dir_axis(ray, out_axis);
}

static int c_fire_hitscan(void *self, const void *decl, const float origin[3], const float axis[9],
                          int has_spread, float spread_deg)
{
    uint8_t parms[0x280];
    uint8_t combined_res[0xA00];
    uint8_t single_res[0xA00];
    uint8_t deferred[0x240];
    void *gm = sh_entity_gamemgr();
    void *fire_snd = NULL;
    const void *tracer_mtr = NULL;
    void *tracers_model = NULL;
    int n_pellets = 1, decl_range = 4096, tracers_stride = 0, tracer_life = 1000, tracer_fade = 150;
    float max_range = 4096.0f, eff_spread = 0.0f, dmg_scale = 1.0f;
    float tracer_spd = 7000.0f, tracer_len = 450.0f, tracer_hgt = 3.0f;
    int parms_live = 0, deferred_live = 0, fired = 0, ok = 0;
    LONG shot_seq;
    uint32_t rng;

    if (!gm || !self || !decl || !origin || !axis ||
        !g_fire_parms_ctor || !g_fire_parms_dtor || !g_fire_parms_exec ||
        !g_resolve_fire_hits || !g_managed_ptr_set || !g_deferred_fire_dtor)
        return 0;

    shot_seq = InterlockedIncrement(&g_ai_hitscan_counter);
    rng = ((uint32_t)shot_seq * 0x9E3779B9u) ^ (uint32_t)(uintptr_t)self ^ GetTickCount();
    if (!rng) rng = 0xA5A55A5Au;

    memset(parms, 0, sizeof parms);
    memset(combined_res, 0, sizeof combined_res);
    memset(deferred, 0, sizeof deferred);

    __try {
        const uint8_t *d = (const uint8_t *)decl;
        int i, got = 0;

        n_pellets = *(const int *)(d + SH_COMBAT_DECL_PROJ_COUNT);
        if (n_pellets < 1) n_pellets = 1;
        if (n_pellets > 16) n_pellets = 16;
        decl_range = *(const int *)(d + SH_COMBAT_DECL_PROJ_MAX_RANGE);
        max_range = (decl_range > 0) ? (float)decl_range : 4096.0f;
        eff_spread = has_spread ? spread_deg : (float)(*(const int *)(d + SH_COMBAT_DECL_PROJ_SPREAD));
        if (eff_spread < 0.0f) eff_spread = 0.0f;
        fire_snd = *(void *const *)(d + SH_COMBAT_DECL_PROJ_FIRE_SND);
        tracer_mtr = *(const void *const *)(d + SH_COMBAT_DECL_PROJ_TRACER_MTR);
        tracers_stride = *(const int *)(d + SH_COMBAT_DECL_PROJ_TRACERS);
        tracer_spd = *(const float *)(d + SH_COMBAT_DECL_PROJ_TRACER_SPD);
        tracer_len = *(const float *)(d + SH_COMBAT_DECL_PROJ_TRACER_LEN);
        tracer_hgt = *(const float *)(d + SH_COMBAT_DECL_PROJ_TRACER_HGT);
        tracer_life = *(const int *)(d + SH_COMBAT_DECL_PROJ_TRACER_LIFE);
        tracer_fade = *(const int *)(d + SH_COMBAT_DECL_PROJ_TRACER_FADE);
        if (!(tracer_spd > 0.0f)) tracer_spd = 7000.0f;
        if (!(tracer_len > 0.0f)) tracer_len = 450.0f;
        if (!(tracer_hgt > 0.0f)) tracer_hgt = 2.0f;
        if (tracer_life <= 0) tracer_life = 1000;
        if (tracer_fade < 0) tracer_fade = 100;
        tracers_model = read_ptr(gm, SH_COMBAT_GM_TRACERS_MODEL);

        for (i = 0; i < 16; i++) {
            uint8_t *mp = deferred + 8u + (size_t)i * 0x20u;
            *(uint32_t *)(mp + 0) = 0x1FFFFFEu;
            *(uint32_t *)(mp + 4) = 0x1FFFFFEu;
        }
        *(uint32_t *)(deferred + 0x218u) = 0x50000u;
        deferred_live = 1;

        g_fire_parms_ctor(parms);
        parms_live = 1;
        g_managed_ptr_set(parms, self);
        memcpy(parms + 0x0D8u, origin, 3 * sizeof(float));
        memcpy(parms + 0x0F0u, axis, 9 * sizeof(float));
        *(const void **)(parms + 0x138u) = decl;
        dmg_scale = attacker_damage_scale(self);
        *(float *)(parms + 0x1E4u) *= dmg_scale;
        *(float *)(parms + 0x20Cu) = max_range;

        for (i = 0; i < n_pellets; i++) {
            float pellet_axis[9];
            perturb_cone_axis(axis, eff_spread, i, n_pellets, &rng, pellet_axis);
            memcpy(parms + 0x114u, pellet_axis, 9 * sizeof(float));
            memset(single_res, 0, sizeof single_res);
            if (!g_fire_parms_exec(gm, parms, single_res, NULL) || *(const int *)single_res < 1)
                continue;
            memcpy(combined_res + 0x004u + (size_t)got * 0x80u, single_res + 0x004u, 0x80u);
            memcpy(combined_res + 0x884u + (size_t)got * 12u,   single_res + 0x884u, 12u);
            memcpy(combined_res + 0x944u + (size_t)got * 4u,    single_res + 0x944u, 4u);
            got++;
        }

        if (got > 0) {
            *(int *)combined_res = got;
            memcpy(parms + 0x114u, axis, 9 * sizeof(float));
            (void)g_resolve_fire_hits(gm, parms, combined_res, deferred, NULL);
            fired = 1;
            if (g_render_tracers_add && tracers_model && tracer_mtr && tracers_stride > 0 &&
                (((unsigned)(shot_seq - 1) % (unsigned)tracers_stride) == 0u)) {
                for (i = 0; i < got; i++) {
                    const float *end_pt = (const float *)(combined_res + 0x004u + (size_t)i * 0x80u + 0x04u);
                    const float *ray_dir = (const float *)(combined_res + 0x884u + (size_t)i * 12u);
                    g_render_tracers_add(tracers_model, tracer_mtr, origin, ray_dir, end_pt,
                                         tracer_spd, tracer_len, tracer_hgt, 1u, 0.05f,
                                         tracer_life, tracer_fade);
                }
            }
        }
        ok = fired;
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }

    __try {
        if (parms_live) g_fire_parms_dtor(parms);
        if (deferred_live) g_deferred_fire_dtor(deferred);
    } __except (av_only(GetExceptionCode())) {
    }

    if (ok && fire_snd) {
        sh_script_earg a[2];
        int chan = sh_script_combat_channel("weapon");
        memset(a, 0, sizeof a);
        a[0].type = 'd';
        a[0].p = fire_snd;
        a[1] = sh_script_earg_int(chan >= 0 ? chan : 0);
        (void)sh_script_api_event(self, "startSoundShader", a, 2, NULL);
    }
    return ok;
}

/* The FX manager's stop of one action. For an action of a decl named with end_effects_at_once that the rule ends
 * at once, the fading bit is set first, so the game's own stop skips its fade branch and clears the action. */
typedef void (*fx_action_stop_fn)(void *mgr, int index, int now, unsigned char immediate, unsigned char recycle);
static fx_action_stop_fn g_fx_stop_target, g_fx_stop_orig;
static int g_fx_stop_failed;

static void fx_action_stop_detour(void *mgr, int index, int now, unsigned char immediate, unsigned char recycle)
{
    if (!immediate && g_fx_hard_n && mgr && index >= 0) {
        __try {
            const uint8_t *decl = *(const uint8_t * const *)((const uint8_t *)mgr + SH_FX_MGR_DECL);
            uint8_t *acts = *(uint8_t * const *)((const uint8_t *)mgr + SH_FX_MGR_ACTIONS);
            if (decl && acts && index < *(const int *)(decl + SH_FX_DECL_COUNT)
                && sh_fx_hard_is(*(const char * const *)(decl + SH_COMBAT_DECL_NAME))) {
                const uint8_t *item = *(const uint8_t * const *)(decl + SH_FX_DECL_ITEMS) + (size_t)index * SH_FX_ITEM_SIZE;
                uint8_t *act = acts + (size_t)index * SH_FX_ACTION_SIZE;
                uint32_t flags = *(const uint32_t *)(act + SH_FX_ACTION_FLAGS);
                if ((flags & SH_FX_ACTION_REQUESTED) && !(flags & SH_FX_ACTION_FADING)) {
                    int start = *(const int *)(act + SH_FX_ACTION_DELAY) + *(const int *)(act + SH_FX_ACTION_REQUEST);
                    if (sh_fx_hard_ends(*(const int *)(item + SH_FX_ITEM_TYPE), item[SH_FX_ITEM_SCREEN_PRT] != 0, now < start))
                        *(uint32_t *)(act + SH_FX_ACTION_FLAGS) = flags | SH_FX_ACTION_FADING;
                }
            }
        } __except (av_only(GetExceptionCode())) { }
    }
    g_fx_stop_orig(mgr, index, now, immediate, recycle);
}

/* A held sound keeps its voice. An accepted model birth gets one seed on its private render model. */
static sh_fx_request_fn g_fx_request_target, g_fx_request_orig;
static int g_fx_request_failed;
static void (*g_fx_model_vector)(void *, void *, const float *);
static volatile LONG g_fx_model_births;

static void fx_action_request_detour(void *mgr, int i, const float *origin, const float *axis,
                                     int time, int tag, void *updater, unsigned char pure_origin)
{
    uint32_t random_before = mgr && g_fx_model_vector ? *(const uint32_t *)((const uint8_t *)mgr + SH_FX_MGR_RANDOM) : 0;
    if (g_fx_hard_n && mgr && i >= 0) {
        int held = 0;
        __try {
            const uint8_t *decl = *(const uint8_t * const *)((const uint8_t *)mgr + SH_FX_MGR_DECL);
            const uint8_t *acts = *(const uint8_t * const *)((const uint8_t *)mgr + SH_FX_MGR_ACTIONS);
            if (decl && acts && i < *(const int *)(decl + SH_FX_DECL_COUNT) &&
                i < *(const int *)((const uint8_t *)mgr + SH_FX_MGR_ACTIONS + 8)) {
                const uint8_t *item = *(const uint8_t * const *)(decl + SH_FX_DECL_ITEMS) + (size_t)i * SH_FX_ITEM_SIZE;
                const uint8_t *act = acts + (size_t)i * SH_FX_ACTION_SIZE;
                if (sh_fx_sound_held(*(const int *)(item + SH_FX_ITEM_TYPE), *(const uint32_t *)(act + SH_FX_ACTION_FLAGS),
                                     item[SH_FX_ITEM_RESTART])
                    && sh_fx_hard_is(*(const char * const *)(decl + SH_COMBAT_DECL_NAME)))
                    held = 1;
            }
        } __except (av_only(GetExceptionCode())) { held = 0; }
        if (held) return;
    }
    if (!sh_fx_request(g_fx_request_orig, mgr, i, origin, axis, time, tag, updater, pure_origin)) return;
    if (g_fx_model_vector) {
        void *model = sh_fx_model_birth(mgr, i, random_before);
        if (model) {
            void *parm = c_decl("renderParm", "gpuparticletexanimparms1");
            if (parm) {
                uint32_t random = *(const uint32_t *)((const uint8_t *)mgr + SH_FX_MGR_RANDOM);
                float value[4] = { sh_fx_model_seed(random, (uint32_t)InterlockedIncrement(&g_fx_model_births)), 0, 0, 0 };
                g_fx_model_vector(model, parm, value);
            }
        }
    }
}

/* The request hook, once per session; a failure leaves the stop hook as it is. */
static int fx_request_hook(void)
{
    void *tramp;
    if (g_fx_request_orig && hook_is_installed((void *)g_fx_request_orig)) return 1;
    if (g_fx_request_failed) return 0;
    if (!g_fx_request_target) {
        g_fx_request_failed = 1;
        combat_log("Effects: the game's action request function was not found.");
        return 0;
    }
    if (memcmp((const void *)g_fx_request_target, k_combat_fx_request_prologue, SH_COMBAT_FX_REQUEST_STOLEN)) {
        g_fx_request_failed = 1;
        combat_log("Effects: the game's action request function has an unexpected entry point.");
        return 0;
    }
    tramp = hook_prepare((void *)g_fx_request_target, (void *)fx_action_request_detour, SH_COMBAT_FX_REQUEST_STOLEN);
    if (!tramp) {
        g_fx_request_failed = 1;
        combat_log("Effects: could not prepare action requests (%s).", hook_last_failure());
        return 0;
    }
    g_fx_request_orig = (sh_fx_request_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_fx_request_orig = NULL;
        g_fx_request_failed = 1;
        combat_log("Effects: could not install action requests.");
        return 0;
    }
    combat_log("Effects: action requests ready.");
    return 1;
}

/* The stop hook, once per session. */
static int fx_stop_hook(void)
{
    void *tramp;
    if (g_fx_stop_orig && hook_is_installed((void *)g_fx_stop_orig)) return 1;
    if (g_fx_stop_failed || !g_fx_stop_target) return 0;
    if (memcmp((const void *)g_fx_stop_target, k_combat_fx_stop_prologue, SH_COMBAT_FX_STOP_STOLEN)) {
        g_fx_stop_failed = 1;
        combat_log("Mod scripts: end_effects_at_once is unavailable in this session: the game function it needs is not the "
                   "expected one (another tool may have changed it).");
        return 0;
    }
    tramp = hook_prepare((void *)g_fx_stop_target, (void *)fx_action_stop_detour, SH_COMBAT_FX_STOP_STOLEN);
    if (!tramp) {
        g_fx_stop_failed = 1;
        combat_log("Mod scripts: end_effects_at_once is unavailable in this session; the hook could not be prepared (%s).",
                   hook_last_failure());
        return 0;
    }
    g_fx_stop_orig = (fx_action_stop_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_fx_stop_orig = NULL;
        g_fx_stop_failed = 1;
        combat_log("Mod scripts: end_effects_at_once is unavailable in this session; the hook could not be installed.");
        return 0;
    }
    combat_log("SCRIPTS: end_effects_at_once hook installed at %p", (void *)g_fx_stop_target);
    return 1;
}

static int c_fx_hard_stops(void)
{
    int stop = fx_stop_hook();
    int request = fx_request_hook();
    return stop || request;
}

static void *clean(const sig_result *r, size_t n, const char *name)
{
    size_t i;
    for (i = 0; r && i < n; ++i)
        if (r[i].name && !strcmp(r[i].name, name) && r[i].status == SIG_OK) return (void *)r[i].addr;
    return NULL;
}

/* A part of the combat calls this executable cannot serve: one log line, and
 * the feature registry's row says why (feature_health.h). */
static void combat_off(const char *why)
{
    combat_log("Mod scripts: %s.", why);
    sh_feature_off(SH_FEATURE_SCRIPT_COMBAT, why);
}

int sh_script_combat_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    static const sh_script_combat_engine engine = {
        c_decl, c_radius_damage, c_explode, c_pain_reaction, c_entity_name, c_fx_condition, c_world,
        c_start_fx, c_stop_fx, c_actor_damage, c_fx_hard_stops, c_is_projectile, NULL, c_twitch_weight,
        NULL, sh_ribbon_view_position, c_actor_damage_ex, c_emp_stun, c_draw_beam, c_beam_reset,
        c_project_decal, c_remove_decal, c_decal_reset, c_set_burn, c_set_effect_owner, c_trace_mask,
        c_is_hitscan_proj, c_fire_hitscan, c_stop_gore_fx
    };
    const IMAGE_NT_HEADERS64 *nt;
    const IMAGE_SECTION_HEADER *sec;
    sig_result r;
    uint32_t fx;
    int i;
    if (!module_base) return 0;
    g_base = module_base;
    sh_render_install(module_base);
    if (sh_sig_resolve_id(module_base, SH_SIG_ScriptTraceQuery, &r) == SIG_OK) g_mask_query = (void *)r.addr;
    nt = (const IMAGE_NT_HEADERS64 *)(module_base + ((const IMAGE_DOS_HEADER *)module_base)->e_lfanew);
    sec = IMAGE_FIRST_SECTION(nt);
    g_text_lo = (size_t)-1;
    g_text_hi = 0;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            if (sec[i].VirtualAddress < g_text_lo) g_text_lo = sec[i].VirtualAddress;
            if (sec[i].VirtualAddress + sec[i].Misc.VirtualSize > g_text_hi)
                g_text_hi = sec[i].VirtualAddress + sec[i].Misc.VirtualSize;
        }
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatRadiusDamage, &r) == SIG_OK)
        g_radius = (radius_fn)r.addr;
    else
        combat_off("the game's radius damage was not found in this executable, so radius_damage and explode do "
                   "nothing");
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatPlayerDamage, &r) == SIG_OK)
        g_player_damage = (actor_damage_fn)r.addr;      /* without it a player takes the damage event */
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatAiDamage, &r) == SIG_OK)
        g_ai_damage = (actor_damage_fn)r.addr;          /* without it a demon takes the damage event */
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatEntStartFx, &r) == SIG_OK)
        g_ent_start_fx = (ent_fx_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatEntStopFx, &r) == SIG_OK)
        g_ent_stop_fx = (ent_fx_fn)r.addr;
    if (!g_ent_start_fx || !g_ent_stop_fx)
        combat_off("the game's entity effect calls were not found in this executable, so play_effect(e, condition) and "
                   "stop_effect(e, condition) do nothing on an effect entity");
    g_fx_stop_all = sh_sig_resolve_id(module_base, SH_SIG_CombatFxStopAll, &r) == SIG_OK
                    ? (fx_stop_all_fn)r.addr : NULL;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFxActionStop, &r) == SIG_OK)
        g_fx_stop_target = (fx_action_stop_fn)r.addr;   /* without it and the request end_effects_at_once answers false */
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFxActionRequest, &r) == SIG_OK)
        g_fx_request_target = (sh_fx_request_fn)r.addr;   /* without it sound requests stay the game's */
    if (sh_sig_resolve_id(module_base, SH_SIG_ModelSetParmVec4, &r) == SIG_OK)
        g_fx_model_vector = (void (*)(void *, void *, const float *))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatAiEmpStunEnter, &r) == SIG_OK) {
        const uint8_t *fn = (const uint8_t *)r.addr;
        g_emp_enter = (ai_emp_enter_fn)fn;
        if (fn[SH_COMBAT_EMP_MEM_KEY_LEA] == 0x48u && fn[SH_COMBAT_EMP_MEM_KEY_LEA + 1] == 0x8Du &&
            fn[SH_COMBAT_EMP_MEM_KEY_LEA + 2] == 0x15u) {
            int32_t disp = 0;
            memcpy(&disp, fn + SH_COMBAT_EMP_MEM_KEY_LEA + 3, sizeof disp);
            g_emp_mem_key = (const void *const *)(fn + SH_COMBAT_EMP_MEM_KEY_LEA + 7 + disp);
        }
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatAiEmpClearMem, &r) == SIG_OK)
        g_emp_clear_mem = (ai_emp_clear_mem_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatAiEmpExit, &r) == SIG_OK)
        g_emp_exit = (ai_emp_exit_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatDeferredAddDecal, &r) == SIG_OK)
        g_deferred_add_decal = (deferred_add_decal_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFireAddBurning, &r) == SIG_OK)
        g_fire_add_burning = (fire_add_burning_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFireRemoveBurning, &r) == SIG_OK)
        g_fire_remove_burning = (fire_remove_burning_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFireParmsCtor, &r) == SIG_OK)
        g_fire_parms_ctor = (fire_parms_ctor_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFireParmsDtor, &r) == SIG_OK)
        g_fire_parms_dtor = (fire_parms_dtor_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatFireParmsExec, &r) == SIG_OK)
        g_fire_parms_exec = (fire_parms_exec_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatResolveFireHits, &r) == SIG_OK)
        g_resolve_fire_hits = (resolve_fire_hits_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_BossManagedAssign, &r) == SIG_OK)
        g_managed_ptr_set = (managed_ptr_set_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_CombatDeferredFireDtor, &r) == SIG_OK)
        g_deferred_fire_dtor = (deferred_fire_dtor_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_RenderModelTracersAdd, &r) == SIG_OK)
        g_render_tracers_add = (render_tracers_add_fn)r.addr;
    g_decl_anchor = (const uint8_t *)clean(results, count, "DeclRegistryAnchor");
    g_decl_register = clean(results, count, "DeclRegisterFile");
    g_decl_type = (type_fn)clean(results, count, "DeclTypeByName");
    g_decl_find = (find_decl_fn)clean(results, count, "DeclFind");
    if (!g_decl_anchor || !g_decl_register || !g_decl_type || !g_decl_find)
        combat_off("the game's decl lookup was not found in this executable, so the combat calls that name a decl "
                   "answer nothing");
    g_vt_ai = SH_RVA(0x2035B30u, 0x204F900u) ? (uintptr_t)module_base + SH_RVA(0x2035B30u, 0x204F900u) : 0;
    fx = sh_script_combat_enum_find(module_base, (uint64_t)(uintptr_t)module_base, "FX_NONE", "FX_EXPLOSIVE_ARMED",
                                    "FX_", &g_fx_count);
    g_fx_table = fx ? module_base + fx : NULL;
    for (i = 1; g_fx_table && i < g_fx_count; i++) {
        /* the tables of several FX_ enums follow one another: fxCondition_t ends where a value 0 starts the next */
        char v[16];
        if (read_cstr((const char *)read_ptr(g_fx_table + (size_t)i * 0x18, 8), v, sizeof v) && !strcmp(v, "0")) {
            g_fx_count = i;
            break;
        }
    }
    if (!g_fx_table || g_fx_count < 2 || g_fx_count > FX_MAX) {
        g_fx_table = NULL;
        g_fx_count = 0;
        combat_off("the game's effect conditions were not found in this executable, so play_effect(e, condition) refuses "
                   "every condition");
    } else {
        g_fx_plasma_stun = c_fx_condition("FX_PLASMA_STUN");
        g_fx_bfg_stun = c_fx_condition("FX_BFG_STUN");
    }
    sh_script_combat_set_engine(&engine);
    if (!fx_request_hook() || !g_fx_model_vector)
        sh_feature_off("model particle random start frames", "the game's model effect calls were unavailable");
    sh_script_combat_register();
    backend_log("SCRIPTS: combat calls resolved");
    return 1;
}

#endif /* SH_SCRIPT_PURE */
