/* Campaign component rules that SnapMap's encounter modifiers do not cover. */
#include "campaign_boss_compat.h"
#include "script/script_api_common.h"
#include "script/script_hooks.h"
#include "script/api/ai/ai_target.h"

typedef void (*component_fn)(void *);
typedef void *(*partner_fn)(void *);
/* Shared component slot 18. Preserve the whole hit, including the wound list. */
typedef void (*damage_fn)(void *, float, uintptr_t, uintptr_t, void *, uintptr_t, uintptr_t,
                          void *, int, void *);
typedef unsigned char (*damage_equal_fn)(const char *, const void *);

static component_fn g_breakpoints, g_guard_recover, g_guard_destroy;
static component_fn g_spider_spawn, g_spider_update, g_spider_destroy, g_pillar_destroy;
static partner_fn g_guard_partner;
static damage_fn g_cyber_damage, g_guard_damage, g_spider_damage;
static damage_equal_fn g_damage_equal;

static int mod_decl(const unsigned char *decl)
{
    const char *name = decl ? *(const char *const *)(decl + 8) : NULL;
    return name && !_strnicmp(name, "mods/", 5);
}

static unsigned char *mod_actor(const unsigned char *c)
{
    return mod_decl(*(void *const *)(c + 0x10)) ? *(void *const *)(c + 8) : NULL;
}

static float actor_max(void *actor)
{
    typedef float (*max_fn)(void *);
    void **vt = *(void ***)actor;
    max_fn get = vt ? (max_fn)vt[0x828 / sizeof(void *)] : NULL;
    float hp = get ? get(actor) : 0;
    return hp > 0 && hp < 2147483648.0f ? hp : 0;
}

/* AiSpawn has filled all 25 component slots and called each initializer
 * by the time it reads the spawn health factor. Slot 11 is too late:
 * it already sees the encounter modifier. Preserve the native getter.
 * The engine validates each component id against its index at spawn. */
typedef float (*factor_fn)(void *);
static factor_fn g_spawn_factor;

typedef struct boss_base {
    const void *actor;
    uint32_t generation;
    float authored;
} boss_base;

/* One fixed entry per game slot, shared by components of the same actor.
 * Spawn publishes the snapshot before damage jobs can see the new actor.
 * A reused slot cannot inherit another actor's or generation's maximum. */
static boss_base g_bases[SH_SCRIPT_ENT_NUMBER_WORLD];

static boss_base *base_slot(const unsigned char *actor)
{
    unsigned slot = *(const unsigned *)(actor + SH_SCRIPT_ENT_NUMBER);
    return slot < SH_SCRIPT_ENT_NUMBER_WORLD ? &g_bases[slot] : NULL;
}

static uint32_t generation(void *actor)
{
    const sh_script_engine *engine = sh_script_api_engine();
    return engine && engine->spawn_id ? engine->spawn_id(actor) : SH_SCRIPT_SPAWN_ID_NONE;
}

/* A private combat FSM cannot rely on the Campaign's one immortal player.
 * Keep the last chosen spawn independent of enemyMemory: a conductor hint
 * can replace currentEnemy while a child is still executing on actionTarget. */
typedef void (*think_fn)(void *, const int *);
typedef void *(*entity_fn)(void *);
typedef int (*relation_fn)(void *, void *);
typedef unsigned char (*percept_fn)(void *, void *, int, int, int, const float *, int, unsigned char);
typedef void (*gather_fn)(void *, float, int, int, int, int, void *);
typedef void (*clear_move_fn)(void *, int);
typedef void (*missile_fn)(void *, void *);
static think_fn g_think;
static entity_fn g_get;
static relation_fn g_awareness, g_faction;
static percept_fn g_percept;
static gather_fn g_gather;
static clear_move_fn g_clear_move;
static sh_ai_assign_fn g_assign;
static missile_fn g_missile;
static component_fn g_swarm;
static sh_ai_assign_fn g_managed;
static void **g_game;

typedef struct boss_choice {
    void *owner;
    uint32_t spawn, chosen;
    int engaged;
    unsigned known, resense;
    int lives[12];
} boss_choice;

static boss_choice g_choices[SH_SCRIPT_ENT_NUMBER_WORLD];

static int campaign_actor(unsigned char *ai)
{
    static const int slots[] = { 7, 17, 19 };
    unsigned char **components = (unsigned char **)(ai + 0x2cce8);
    for (int i = 0; i < _countof(slots); ++i) {
        unsigned char *c = components[slots[i]];
        if (c && mod_actor(c) == ai) return 1;
    }
    return 0;
}

static boss_choice *choice_for(unsigned char *ai)
{
    unsigned slot = *(unsigned *)(ai + SH_SCRIPT_ENT_NUMBER);
    uint32_t id;
    boss_choice *s;
    if (slot >= _countof(g_choices)) return NULL;
    id = generation(ai);
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return NULL;
    s = &g_choices[slot];
    if (s->owner != ai || s->spawn != id) {
        memset(s, 0, sizeof *s);
        s->owner = ai;
        s->spawn = id;
        s->chosen = SH_SCRIPT_SPAWN_ID_NONE;
    }
    return s;
}

/* The common case needs just the two verified vtables. Allow derived
 * actors through reflection if a renderer reports a more specific type. */
static int actor_kind(const sh_script_engine *e, void *p)
{
    int kind;
    if (!p || !e) return SH_SCRIPT_KIND_GONE;
    kind = e->kind ? e->kind(p) : SH_SCRIPT_KIND_OTHER;
    if (kind != SH_SCRIPT_KIND_OTHER || !e->is_class) return kind;
    if (e->is_class(p, "idPlayer") == 1) return SH_SCRIPT_KIND_PLAYER;
    if (e->is_class(p, "idAI2") == 1) return SH_SCRIPT_KIND_AI;
    return kind;
}

/* The snapshot's emotion can outlive either actor's team. Recheck both
 * the actor and the engine's hostility test at consumption, too. */
static int hostile(unsigned char *ai, unsigned char *p, boss_choice *s, unsigned *pending)
{
    typedef unsigned char (*test_fn)(void *, void *);
    const sh_script_engine *e = sh_script_api_engine();
    int kind, player, team;
    unsigned bit = 0;
    void **vt;
    if (!s || !p || p == ai) return 0;
    kind = actor_kind(e, p);
    player = kind == SH_SCRIPT_KIND_PLAYER;
    if (!player && kind != SH_SCRIPT_KIND_AI) return 0;
    if (player) {
        unsigned n = *(unsigned *)(p + SH_SCRIPT_ENT_NUMBER);
        int life = *(int *)(p + SH_AI_PLAYER_LIFE);
        if (n >= _countof(s->lives)) return 0;
        bit = 1u << n;
        if ((s->known & bit) && s->lives[n] != life) s->resense |= bit;
        s->known |= bit;
        s->lives[n] = life;
    }
    if (!sh_ai_target_live(p, player)) {
        s->resense |= bit;
        return 0;
    }
    team = *(int *)(ai + 0xb7c);
    vt = *(void ***)ai;
    if (team == 5 || (team != 4 && team == *(int *)(p + 0xb7c)) ||
        !((test_fn)vt[189])(ai, p)) return 0;
    if (team == 4) {
        void *a = ((entity_fn)vt[222])(ai), *b = ((entity_fn)(*(void ***)p)[222])(p);
        if (!a || !b || (unsigned)g_faction(a, b) >= 3) return 0;
    }
    if (pending) *pending = s->resense & bit;
    else if (s->resense & bit) return 0;
    return 1;
}

static void *chosen_target(unsigned char *ai)
{
    const sh_script_engine *e = sh_script_api_engine();
    boss_choice *s = choice_for(ai);
    void *p;
    if (!s || !e || !e->resolve || s->chosen == SH_SCRIPT_SPAWN_ID_NONE) return NULL;
    p = e->resolve(s->chosen);
    return hostile(ai, p, s, NULL) ? p : NULL;
}

/* Only a lost fight opens the rear arc. A ray, not a distance test or
 * last life's confirmation, supplies sight. Keep the initial wake policy. */
static int visible(const sh_script_engine *e, uint32_t self, uint32_t id,
                   const float from[3], const float to[3])
{
    sh_script_trace tr;
    float a[3] = { from[0], from[1], from[2] + 40.0f };
    float b[3] = { to[0], to[1], to[2] + 40.0f };
    return e->trace && e->trace(a, b, self, &tr) &&
           (tr.fraction >= 1.0f || tr.hit_spawn_id == id);
}

static void select_hostile(unsigned char *ai, int now)
{
    const sh_script_engine *e = sh_script_api_engine();
    boss_choice *s = choice_for(ai);
    unsigned char *sense = ai + SH_AI_OFF_PERCEPTION;
    unsigned char *rows = *(unsigned char **)(sense + SH_AI_REL_ROWS);
    int n = *(int *)(sense + SH_AI_REL_COUNT);
    void *enemy = g_get(ai + SH_AI_OFF_ENEMY), *action = g_get(ai + SH_AI_ACTION_TARGET);
    void *pick = NULL, *held;
    uint32_t next = SH_SCRIPT_SPAWN_ID_NONE;
    float at[3], best = 0, dest[3] = {0};
    int rank = 9, promote = 0;
    if (!s || !e || !e->origin || !e->resolve || !e->origin(ai, at) ||
        n < 0 || n > 4096 || (n && !rows)) return;
    held = chosen_target(ai);
    if (!s->engaged && (enemy || action)) {
        void *initial = action ? action : enemy;
        s->engaged = 1;
        if (hostile(ai, initial, s, NULL)) held = initial;
    }
    if (held && g_awareness(sense, held) != 3) held = NULL;
    for (int i = 0; i < n; ++i) {
        unsigned char *row = rows + i * SH_AI_REL_SIZE;
        void *p = g_get(row + SH_AI_REL_ENTITY);
        int emotion = *(int *)(row + SH_AI_REL_EMOTION);
        unsigned pending = 0;
        float pos[3], x, y, z, dist;
        int confirmed;
        uint32_t id;
        if (emotion < 4 || emotion > 8 || !hostile(ai, p, s, &pending) || !e->origin(p, pos)) continue;
        id = generation(p);
        if (id == SH_SCRIPT_SPAWN_ID_NONE) continue;
        x = pos[0] - at[0]; y = pos[1] - at[1]; z = pos[2] - at[2];
        dist = x*x + y*y + z*z;
        if (!(dist < 1e8f) && *(uint32_t *)row != SH_AI_REL_NO_ENTITY) continue;
        confirmed = g_awareness(sense, p) == 3;
        if (pending || !confirmed) {
            if ((!pending && (!s->engaged || held)) || !visible(e, s->spawn, id, at, pos)) continue;
            s->resense &= ~pending;
        }
        if (p != held && (emotion > rank || (emotion == rank && dist >= best))) continue;
        pick = p;
        next = id;
        promote = !confirmed || pending;
        memcpy(dest, pos, sizeof dest);
        rank = emotion;
        best = dist;
        if (p == held) break;
    }
    if (promote) g_percept(sense, pick, 2, 3, 4, dest, now, 1);
    if (next != s->chosen || pick != enemy || pick != action ||
        *(uint32_t *)(ai + SH_AI_PENDING_TARGET) != SH_AI_REL_NO_ENTITY ||
        (!pick && (*(uint32_t *)(ai + SH_AI_OFF_ENEMY) != SH_AI_REL_NO_ENTITY ||
                   *(uint32_t *)(ai + SH_AI_ACTION_TARGET) != SH_AI_REL_NO_ENTITY))) {
        void *move = *(void **)(ai + SH_AI_OFF_MOVE_FSM);
        if (move && next != s->chosen && s->chosen != SH_SCRIPT_SPAWN_ID_NONE) g_clear_move(move, 0);
        sh_ai_commit_target(ai, pick, s->chosen, g_assign);
    }
    s->chosen = next;
    if (pick) s->engaged = 1;
}

static void boss_think(void *actor, const int *time)
{
    if (campaign_actor(actor) && sh_ai_target_live(actor, 0)) select_hostile(actor, *time);
    g_think(actor, time);
}

/* Filter only the condition's temporary list. Never remove a relation
 * from the observer's senses, including when a team flip is temporary. */
static void boss_relations(void *sense, float distance, int r0, int r1, int e0, int e1, void *list)
{
    unsigned char *ai = *(void **)((unsigned char *)sense + 8);
    int *count = (int *)((unsigned char *)list + 8);
    unsigned char *rows;
    boss_choice *s;
    int out = 0;
    g_gather(sense, distance, r0, r1, e0, e1, list);
    if (!ai || e1 < 4 || e0 > 8 || !campaign_actor(ai) || !(s = choice_for(ai))) return;
    rows = *(unsigned char **)list;
    for (int i = 0; i < *count; ++i) {
        unsigned char *row = rows + SH_AI_REL_SIZE * i;
        int emotion = *(int *)(row + SH_AI_REL_EMOTION);
        if (emotion >= 4 && emotion <= 8) {
            void *p = g_get(row + SH_AI_REL_ENTITY);
            uint32_t id;
            if (!hostile(ai, p, s, NULL)) continue;
            id = generation(p);
            if (id == SH_SCRIPT_SPAWN_ID_NONE ||
                (s->chosen != SH_SCRIPT_SPAWN_ID_NONE && id != s->chosen)) continue;
            /* Unlimited overrides use NONE to skip the distance test. That
             * test has already run. The obsolete check needs the real id. */
            if (*(uint32_t *)row == SH_AI_REL_NO_ENTITY) *(uint32_t *)row = id;
        }
        if (out != i) memcpy(rows + SH_AI_REL_SIZE * out, row, SH_AI_REL_SIZE);
        ++out;
    }
    *count = out;
}

/* Non-modded callers keep the virtual getter, including split-screen
 * semantics. Some geometry queries dereference the result unconditionally.
 * Use the owner's transform while unwinding, never as a damage recipient. */
static void *stock_player(void *game)
{
    return ((entity_fn)(*(void ***)game)[101])(game);
}

static void *actor_point(void *game, unsigned char *ai)
{
    void *p;
    if (!campaign_actor(ai)) return stock_player(game);
    p = chosen_target(ai);
    return p ? p : ai;
}

static void *opponent_origin(unsigned char *handle)
{
    unsigned char *ai = handle - SH_AI_OFF_ENEMY;
    if (!campaign_actor(ai)) return g_get(handle);
    return actor_point(NULL, ai);
}

static void *advance_target(void *handle, void *unused, void *unused2, unsigned char *actor)
{
    (void)unused; (void)unused2;
    return campaign_actor(actor) ? chosen_target(actor) : g_get(handle);
}

static void *component_point(void *game, void *component)
{
    unsigned char *ai = mod_actor(component);
    void *p;
    if (!ai) return stock_player(game);
    p = chosen_target(ai);
    return p ? p : ai;
}

static void *component_target(void *game, void *component)
{
    unsigned char *ai = mod_actor(component);
    return ai ? chosen_target(ai) : stock_player(game);
}

/* The pillar weighting reads a player's eye and view axis. Use the
 * equivalent physics vectors on a demon, not player-only virtuals. */
static void *pillar_vector(void *game, void *component, int axis)
{
    typedef void *(*vector_fn)(void *, int);
    const sh_script_engine *e = sh_script_api_engine();
    unsigned char *p = component_point(game, component);
    if (mod_actor(component) && actor_kind(e, p) != SH_SCRIPT_KIND_PLAYER) {
        void *physics = *(void **)(p + 0x808);
        return ((vector_fn)(*(void ***)physics)[axis ? 17 : 16])(physics, 0);
    }
    return ((entity_fn)(*(void ***)p)[axis ? 109 : 110])(p);
}

static void *pillar_origin(void *game, void *component) { return pillar_vector(game, component, 0); }
static void *pillar_axis(void *game, void *component) { return pillar_vector(game, component, 1); }

static void *damage_target(void *component, void *frame)
{
    (void)frame;
    return component_target(*g_game, component);
}

static void *beam_hit(void *component, unsigned char *frame)
{
    const sh_script_engine *e = sh_script_api_engine();
    unsigned char *ai = mod_actor(component);
    void *p;
    if (!ai) return stock_player(*g_game);
    /* The trace is at RBP+f0, contactInfo.spawnId at trace+6c. */
    p = e && e->resolve ? e->resolve(*(uint32_t *)(frame + 0x15c)) : NULL;
    return hostile(ai, p, choice_for(ai), NULL) ? p : NULL;
}

static void aim_missile(void *missile, void *player, void *unused, unsigned char *shooter)
{
    const sh_script_engine *e = sh_script_api_engine();
    unsigned char *owner = NULL;
    (void)unused;
    if (e && e->resolve) {
        owner = e->resolve(*(uint32_t *)(shooter + 0x28e4));
        if (actor_kind(e, owner) == SH_SCRIPT_KIND_AI && campaign_actor(owner))
            player = chosen_target(owner);
    }
    if (player) g_missile(missile, player);
}

/* The shooter's ignoreEntity is the Cyberdemon. Flight can resample the
 * managed target after launch. Detach on loss so the normal ballistic
 * path keeps the last point without homing on an ally or a new life. */
static void swarm_update(void *entity)
{
    unsigned char *missile = entity;
    const sh_script_engine *e = sh_script_api_engine();
    if (e && e->resolve) {
        unsigned char *ai = e->resolve(*(uint32_t *)(missile + 0x14f0c));
        if (actor_kind(e, ai) == SH_SCRIPT_KIND_AI && campaign_actor(ai)) {
            void *p = sh_ai_target_live(ai, 0) ? chosen_target(ai) : NULL;
            if (*(uint32_t *)(missile + 0x14eec) != (p ? generation(p) : SH_SCRIPT_SPAWN_ID_NONE))
                g_managed(missile + 0x14ee8, p);
        }
    }
    g_swarm(entity);
}

static float spawn_factor(void *entity)
{
    static const int slots[] = { 7, 17, 19 }; /* Cyberdemon, Guard, Spider */
    unsigned char *actor = entity;
    unsigned char **components = (unsigned char **)(actor + 0x2cce8);
    boss_base *base = base_slot(actor);
    for (int i = 0; base && i < _countof(slots); ++i) {
        unsigned char *c = components[slots[i]];
        if (c && mod_actor(c) == actor) {
            uint32_t id = generation(actor);
            if (base->actor != actor || base->generation != id) {
                base->actor = actor;
                base->generation = id;
                base->authored = actor_max(actor);
            }
            break;
        }
    }
    return g_spawn_factor(actor);
}

static float live_max(unsigned char *actor, const boss_base *base)
{
    if (!base || base->actor != actor || base->authored <= 0 ||
        base->generation == SH_SCRIPT_SPAWN_ID_NONE || base->generation == SH_SCRIPT_SPAWN_ID_WORLD ||
        base->generation != generation(actor)) return 0;
    return actor_max(actor);
}

static void forget_base(unsigned char *actor)
{
    boss_base *base = base_slot(actor);
    if (base && base->actor == actor) memset(base, 0, sizeof *base);
}

/* Cyberdemon and Spider already save GetMaxHealth at init. Their native
 * percentage checks need the post-modifier maximum, even when Spider
 * enters group two with partial current HP. */
static void refresh_max(unsigned char *c, size_t offset)
{
    void *actor = mod_actor(c);
    float hp = actor ? live_max(actor, base_slot(actor)) : 0;
    if (hp >= 1) *(int *)(c + offset) = (int)hp;
}

static void cyber_breakpoints(void *component)
{
    refresh_max(component, 0x230);
    g_breakpoints(component);
}

/* Only the three checked Campaign arc calls use this predicate. A nested
 * stock hit must suspend the extension for the duration of that hit. */
static __declspec(thread) int g_mod_damage;

static unsigned char campaign_arc(const char *name, const void *expected)
{
    if (g_mod_damage && name &&
        (!strcmp(name, "damage/player/mp/power/bfg_tendril") ||
         !strcmp(name, "damage/player/coop/loadout/bfg_mp_base_tendril"))) return 1;
    return g_damage_equal(name, expected);
}

static void cyber_damage(void *component, float amount, uintptr_t a, uintptr_t b, void *hit,
                         uintptr_t d, uintptr_t e, void *location, int count, void *wounds)
{
    int prior = g_mod_damage;
    g_mod_damage = mod_actor(component) != NULL;
    __try {
        g_cyber_damage(component, amount, a, b, hit, d, e, location, count, wounds);
    } __finally {
        g_mod_damage = prior;
    }
}

/* A managed handle can contain just the requested spawn id. The engine
 * adapter resolves it through game +0x7f8, including the generation check.
 * Never retire the owner or follow the stale pointer of a different id. */
static void retire_helper(const unsigned char *handle, const void *owner)
{
    const sh_script_engine *engine = sh_script_api_engine();
    uint32_t id = *(const uint32_t *)(handle + 4);
    unsigned char *entity;
    if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) return;
    entity = id == *(const uint32_t *)handle ? *(void *const *)(handle + 8) : NULL;
    if (!entity && engine && engine->resolve) entity = engine->resolve(id);
    if (entity && entity != owner && !entity[0x3dc]) {
        void **vt = *(void ***)entity;
        ((component_fn)vt[0x58 / sizeof(void *)])(entity);
    }
}

static void guard_destroy(void *component)
{
    unsigned char *c = component, *actor = mod_actor(c);
    if (actor) {
        forget_base(actor);
        retire_helper(c + 0x200, actor);
    }
    g_guard_destroy(c);
}

static void *guard_partner(void *component)
{
    unsigned char *other = g_guard_partner(component);
    unsigned char *actor = mod_actor(component);
    if (actor && other && (*(int *)(actor + 0xb7c) != *(int *)(other + 0xb7c) ||
                           !sh_ai_target_live(other, 0))) return NULL;
    return other;
}

/* The shared stage pool stays in authored units. Only absolute body
 * thresholds and recovery amounts are expressed in live HP. */
static float guard_scale(unsigned char *actor, float *live)
{
    const boss_base *base = base_slot(actor);
    *live = live_max(actor, base);
    return *live > 0 ? *live / base->authored : 1;
}

static void guard_recover(void *component)
{
    unsigned char *c = component, *actor = mod_actor(c);
    float live, scale = actor ? guard_scale(actor, &live) : 1;
    if (scale == 1) g_guard_recover(c);
    else {
        /* Recovery only reads owner, weapon type and the recovery scalar.
         * Let the native setter modify the real actor. */
        unsigned char view[0x288], decl[0x1b0];
        memcpy(view, c, sizeof view);
        memcpy(decl, *(void **)(c + 0x10), sizeof decl);
        *(float *)(decl + 0x110) *= scale;
        *(void **)(view + 0x10) = decl;
        g_guard_recover(view);
    }
}

static void guard_damage(void *component, float amount, uintptr_t a, uintptr_t b, void *hit,
                         uintptr_t d, uintptr_t e, void *location, int count, void *wounds)
{
    unsigned char *c = component, *original = *(void **)(c + 0x10);
    unsigned char *actor = mod_actor(c);
    unsigned char decl[0x1b0];
    int prior = g_mod_damage;
    if (actor) {
        float live, scale = guard_scale(actor, &live);
        /* Group registration can clear removeHealthWhenDamaged even for
         * opponents. A Guard without an allied twin uses its own body. */
        if (c[0x1fd] && !(actor[0xbf88] & 0x20) && !guard_partner(c))
            actor[0xbf88] |= 0x20;
        if (!(actor[0xbf88] & 0x20)) amount /= scale;
        else {
            float fraction = *(float *)(actor + 0xc2b4);
            memcpy(decl, original, sizeof decl);
            if (!actor[0xc2b0]) *(float *)(decl + 0x10c) = -1.0f;
            else if (live > 0 && fraction > 0 && fraction <= 1)
                *(float *)(decl + 0x10c) = live * fraction;
            else *(float *)(decl + 0x10c) *= scale;
            *(void **)(c + 0x10) = decl;
        }
    }
    g_mod_damage = actor != NULL;
    __try {
        g_guard_damage(c, amount, a, b, hit, d, e, location, count, wounds);
    } __finally {
        g_mod_damage = prior;
        if (*(void **)(c + 0x10) == decl) *(void **)(c + 0x10) = original;
    }
}

static void spider_sync_threshold(const unsigned char *c)
{
    unsigned char *actor = mod_actor(c);
    if (!actor) return;
    /* Same-decl Spiders hold separate live arrays. CanSyncAttack checks this
     * ratio before the execution-only requirements can see wounded cover. */
    unsigned char *groups = *(void **)(actor + 0xb670);
    int count = *(int *)(actor + 0xb678), capacity = *(int *)(actor + 0xb67c);
    if (!groups || count <= 0 || count > capacity) return;
    float ratio = (c[0x4982] || *(const int *)(c + 0x2b30) == 2) ? 1.0f : 1e-6f;
    for (int i = 0; i < count; ++i) *(float *)(groups + (size_t)i * 0x28 + 8) = ratio;
}

/* Slot 11 builds a 10x10 grid from horizontal traces. The Z copied
 * from spawnPosition is the encounter's raised insertion point. Each
 * pillar interpolates to the selected grid point for 600 ms. Correct
 * the source once, before any effect, physics or attachment consumes it. */
static void spider_spawn(void *component)
{
    unsigned char *c = component;
    int i;
    g_spider_spawn(c);
    if (!mod_actor(c)) return;
    spider_sync_threshold(c);
    for (i = 0; i < 100; ++i) {
        float *p = (float *)(c + 0x3338 + i * 0x38);
        float start[3] = { p[0], p[1], p[2] + 48.0f };
        float end[3] = { p[0], p[1], p[2] - 512.0f };
        float hit[3], normal[3];
        if (sh_script_api_world_trace(start, end, hit, normal) && normal[2] >= 0.7f)
            p[2] = hit[2];
    }
}

static void spider_update(void *component)
{
    refresh_max(component, 0x2b40);
    g_spider_update(component);
    spider_sync_threshold(component);
}

/* The last damage threshold queues wounded cover and turns off health
 * loss. Keep the override local to this hit, including nested callbacks. */
static void spider_damage(void *component, float amount, uintptr_t a, uintptr_t b, void *hit,
                          uintptr_t d, uintptr_t e, void *location, int count, void *wounds)
{
    unsigned char *c = component, *original = *(void **)(c + 0x10);
    unsigned char view[0x2c0];
    int prior = g_mod_damage;
    unsigned char *actor = mod_actor(c);
    int single = 0;
    if (actor) {
        float fraction = *(float *)(actor + 0xc2b4);
        if (!actor[0xc2b0] || (fraction > 0 && fraction <= 1)) {
            memcpy(view, original, sizeof view);
            *(float *)(view + 0x1dc) = actor[0xc2b0] ? fraction : -1.0f;
            *(void **)(c + 0x10) = view;
        }
        if (!actor[0xc2b0] && (c[0x4cdd] || c[0x4982])) actor[0xbf88] |= 0x20;
        /* A negative first transition keeps the initial arsenal. The
         * native damage routine only checks the final cover threshold
         * for group two. Expose the terminal group for that hit alone. */
        single = actor[0xc2b0] && *(int *)(c + 0x2b30) == 0 &&
                 *(float *)(original + 0x1d0) < 0 && *(float *)(original + 0x1dc) > 0;
        if (single) *(int *)(c + 0x2b30) = 1;
    }
    g_mod_damage = actor != NULL;
    __try {
        g_spider_damage(c, amount, a, b, hit, d, e, location, count, wounds);
    } __finally {
        g_mod_damage = prior;
        if (single && *(int *)(c + 0x2b30) == 1) *(int *)(c + 0x2b30) = 0;
        if (*(void **)(c + 0x10) == view) *(void **)(c + 0x10) = original;
        spider_sync_threshold(c);
    }
}

/* The native destructor drops references. The map that normally owns
 * these entities in Campaign does not end when a placed encounter ends. */
static void spider_destroy(void *component)
{
    static const struct { unsigned offset, stride; } lists[] = {
        {0x2a48, 32}, {0x32e0, 32}, {0x4938, 72}, {0x4d08, 32}
    }; /* impacts, pillars, cloud records (fxEnt first), beam speakers */
    unsigned char *c = component;
    void *actor = mod_actor(c);
    if (actor) {
        size_t i;
        forget_base(actor);
        retire_helper(c + 0x2f10, actor);
        for (i = 0; i < sizeof lists / sizeof lists[0]; ++i) {
            unsigned char *list = c + lists[i].offset, *rows = *(void **)list;
            int n = *(int *)(list + 8), j;
            if (!rows || n > *(int *)(list + 12)) continue;
            for (j = 0; j < n; ++j) retire_helper(rows + (size_t)j * lists[i].stride, actor);
        }
        /* deathCollisionHullEnt is already removed by the original. */
    }
    g_spider_destroy(c);
}

/* A lethal hit can end the encounter while a broken pillar is still
 * lowering its stump. The pillar destructor only drops the reference. */
static void pillar_destroy(void *entity)
{
    unsigned char *p = entity;
    if (mod_decl(*(void **)(p + 0x6d0))) retire_helper(p + 0xe20, entity);
    g_pillar_destroy(entity);
}

#ifndef SH_CAMPAIGN_BOSS_COMPAT_TEST
#include "near_page.h"
#include "patch.h"

typedef struct boss_hook {
    sh_sig_id id;
    size_t stolen;
    void *callback;
    void **original;
} boss_hook;

#define BOSS_HOOK(name, callback, original) \
    { SH_SIG_##name, SH_SIG_STEAL_##name, (void *)callback, (void **)&original }

static int redirect_call(const sig_result *site, const sig_result *target,
                         void *callback, sh_patch_handle *patch, int pass_shooter)
{
    unsigned char before[5] = { 0xe8 }, after[5] = { 0xe8 };
    int32_t distance;
    void *relay = sh_near_call_relay(site->addr, callback, pass_shooter);
    if (!relay) return 0;
    distance = (int32_t)(target->addr - (site->addr + 5));
    memcpy(before + 1, &distance, sizeof distance);
    distance = (int32_t)((uintptr_t)relay - (site->addr + 5));
    memcpy(after + 1, &distance, sizeof distance);
    if (code_patch_call_sig(site, before, after, patch) == B2_PATCH_OK) return 1;
    if (!patch->live || code_unpatch(patch) == B2_PATCH_OK) VirtualFree(relay, 0, MEM_RELEASE);
    return 0;
}

int sh_campaign_boss_capture_install(const sig_result *results, size_t count)
{
    static sh_patch_handle patch;
    const sig_result *spawn = sig_lookup(results, count, "AiSpawn");
    const sig_result *factor = sig_lookup(results, count, "CampaignBossSpawnFactor");
    sig_result site;
    if (patch.live) return 1;
    if (!sh_campaign_boss_call_site(SH_SIG_AiSpawn, spawn, factor, &site)) return 0;
    g_spawn_factor = (factor_fn)factor->addr;
    return redirect_call(&site, factor, (void *)spawn_factor, &patch, 0);
}

/* Each group owns its own rollback. The damage hook is last, so the
 * shared comparison only runs with its per-hit context installed. */
static int install_group(const sig_result *results, size_t count, const boss_hook *hooks,
                         size_t n, sh_patch_handle *arc)
{
    sig_result site;
    const sig_result *equal = NULL;
    size_t i;
    if (*hooks[n - 1].original) return !arc || arc->live;
    if (arc) {
        sh_sig_id id = hooks[n - 1].id;
        const sig_result *damage = sig_lookup(results, count, sh_sig_name(id));
        equal = sig_lookup(results, count, "DamageNameEqual");
        if (!sh_campaign_boss_call_site(id, damage, equal, &site)) return 0;
    }
    for (i = 0; i < n; ++i) {
        const boss_hook *h = &hooks[i];
        const sig_result *r = sig_lookup(results, count, sh_sig_name(h->id));
        *h->original = sh_prepare_detour_sig(r, h->callback, h->stolen);
        if (!*h->original) goto fail;
    }
    for (i = 0; i < n; ++i)
        if (sh_commit_detour(*hooks[i].original) != B2_PATCH_OK) goto fail;
    if (arc) {
        g_damage_equal = (damage_equal_fn)equal->addr;
        if (!redirect_call(&site, equal, (void *)campaign_arc, arc, 0)) goto fail;
    }
    return 1;
fail:
    while (n) {
        void **original = hooks[--n].original;
        if (*original && sh_uninstall_detour(*original)) *original = NULL;
    }
    return 0;
}

/* Keep the game singleton in RCX, pass the saved owner in RDX, and
 * preserve the two interleaved conversions. Damage sites also consume
 * the singleton load so a null result can branch past the damage block. */
static int replace_getter(const boss_site *x, const sig_result *fn, sh_patch_handle *patch)
{
    void *callback, *relay;
    unsigned char buf[24], before[24];
    size_t len, n = 0;
    int damage = x->kind >= BOSS_RADIUS;
    int32_t rel;
    sig_result site;
    if (!boss_getter_window(x, fn, &site, &len)) return 0;
    switch (x->kind) {
    case BOSS_ACTOR: callback = actor_point; break;
    case BOSS_COMPONENT: callback = component_point; break;
    case BOSS_ORIGIN: callback = pillar_origin; break;
    case BOSS_AXIS: callback = pillar_axis; break;
    case BOSS_RADIUS:
    case BOSS_IMPACT: callback = damage_target; break;
    case BOSS_BEAM: callback = beam_hit; break;
    default: callback = component_target; break;
    }
    memcpy(before, (void *)site.addr, len);
    memset(buf, 0x90, sizeof buf);
    if (x->convert) { memcpy(buf, before + 3, 4); n = 4; }
    buf[n++] = x->reg >= 8 ? 0x49 : 0x48;
    buf[n++] = 0x8b;
    buf[n++] = (unsigned char)((damage ? 0xc8 : 0xd0) | (x->reg & 7));
    if (damage) {
        void **game;
        memcpy(&rel, before + 3, 4);
        game = (void **)(site.addr + 7 + rel);
        if (g_game && g_game != game) return 0;
        g_game = game;
        memcpy(buf + n, "\x48\x8b\xd5", 3); /* RDX = frame */
        n += 3;
    }
    relay = sh_near_call_relay(site.addr + n, callback, 0);
    if (!relay) return 0;
    buf[n++] = 0xe8;
    rel = (int32_t)((uintptr_t)relay - (site.addr + n + 4));
    memcpy(buf + n, &rel, 4);
    n += 4;
    if (damage) {
        /* For a radius check, reuse the preceding JE with ZF still set. */
        memcpy(buf + n, "\x48\x85\xc0\x74", 4);
        buf[n + 4] = x->kind == BOSS_RADIUS ? (unsigned char)-22 : (unsigned char)(x->skip - 6);
    }
    if (code_patch_sig(&site, before, buf, len, patch) == B2_PATCH_OK) return 1;
    if (!patch->live) VirtualFree(relay, 0, MEM_RELEASE);
    return 0;
}

int sh_campaign_boss_targets_install(const sig_result *results, size_t count)
{
    static const boss_hook hooks[] = {
        BOSS_HOOK(CyberSwarmUpdate, swarm_update, g_swarm),
        BOSS_HOOK(BossThink, boss_think, g_think)
    };
    static sh_patch_handle patches[_countof(boss_sites) + _countof(boss_refs) + 2];
    const sig_result *r;
    sig_result social, gather, shot, aim, ref;
    size_t i;
    if (g_think) return 1;
#define BIND_BOSS(var, type, name) do { \
    r = sig_lookup(results, count, #name); \
    if (!r || r->status != SIG_OK || !r->addr) return 0; \
    var = (type)r->addr; \
} while (0)
    BIND_BOSS(g_get, entity_fn, AiEntityPtrGet);
    BIND_BOSS(g_assign, sh_ai_assign_fn, AiAssignReference);
    BIND_BOSS(g_awareness, relation_fn, AiGetAwareness);
    BIND_BOSS(g_faction, relation_fn, AiFactionRelation);
    BIND_BOSS(g_percept, percept_fn, BossPercept);
    BIND_BOSS(g_clear_move, clear_move_fn, AiClearMove);
    BIND_BOSS(g_managed, sh_ai_assign_fn, BossManagedAssign);
    BIND_BOSS(g_missile, missile_fn, CyberMissileAim);
#undef BIND_BOSS
    aim = *r;
    if (!boss_direct_site(sig_lookup(results, count, "BossSocial"), 0, &social, &gather) ||
        !boss_direct_site(sig_lookup(results, count, "CyberMissileThink"), 1, &shot, &aim)) return 0;
    g_gather = (gather_fn)gather.addr;
    for (i = 0; i < _countof(boss_sites); ++i) {
        const boss_site *x = &boss_sites[i];
        r = sig_lookup(results, count, sh_sig_name(x->id));
        if (!replace_getter(x, r, &patches[i])) goto fail;
    }
    for (size_t j = 0; j < _countof(boss_refs); ++j, ++i) {
        const boss_reference *x = &boss_refs[j];
        const sig_result *get = sig_lookup(results, count, "AiEntityPtrGet");
        int advance = x->id == SH_SIG_CyberAdvance;
        r = sig_lookup(results, count, sh_sig_name(x->id));
        if (!boss_reference_site(x, r, get, &ref) ||
            !redirect_call(&ref, get, advance ? (void *)advance_target : (void *)opponent_origin,
                           &patches[i], advance)) goto fail;
    }
    if (!redirect_call(&social, &gather, boss_relations, &patches[i], 0) ||
        !redirect_call(&shot, &aim, aim_missile, &patches[i + 1], 1) ||
        !install_group(results, count, hooks, _countof(hooks), NULL)) goto fail;
    return 1;
fail:
    for (i = _countof(patches); i; --i)
        if (patches[i - 1].live) code_unpatch(&patches[i - 1]);
    return 0;
}

int sh_campaign_boss_health_install(const sig_result *results, size_t count)
{
    static const boss_hook hook = BOSS_HOOK(CyberdemonSetupBreakpoints, cyber_breakpoints, g_breakpoints);
    return install_group(results, count, &hook, 1, NULL);
}

int sh_campaign_boss_cyber_install(const sig_result *results, size_t count)
{
    static sh_patch_handle arc;
    static const boss_hook hook = BOSS_HOOK(CyberdemonDamage, cyber_damage, g_cyber_damage);
    return install_group(results, count, &hook, 1, &arc);
}

int sh_campaign_boss_guard_install(const sig_result *results, size_t count)
{
    static sh_patch_handle arc;
    static const boss_hook hooks[] = {
        BOSS_HOOK(OliviasGuardDestroy, guard_destroy, g_guard_destroy),
        BOSS_HOOK(OliviasGuardPartner, guard_partner, g_guard_partner),
        BOSS_HOOK(OliviasGuardRecover, guard_recover, g_guard_recover),
        BOSS_HOOK(OliviasGuardDamage, guard_damage, g_guard_damage)
    };
    return install_group(results, count, hooks, _countof(hooks), &arc);
}

int sh_campaign_boss_spider_install(const sig_result *results, size_t count)
{
    static sh_patch_handle arc;
    static const boss_hook hooks[] = {
        BOSS_HOOK(SpiderPillarDestroy, pillar_destroy, g_pillar_destroy),
        BOSS_HOOK(SpiderMastermindSpawn, spider_spawn, g_spider_spawn),
        BOSS_HOOK(SpiderMastermindDestroy, spider_destroy, g_spider_destroy),
        BOSS_HOOK(SpiderMastermindUpdate, spider_update, g_spider_update),
        BOSS_HOOK(SpiderMastermindDamage, spider_damage, g_spider_damage)
    };
    return install_group(results, count, hooks, _countof(hooks), &arc);
}
#endif
