/* Campaign component rules that SnapMap's encounter modifiers do not cover. */
#include "campaign_boss_compat.h"
#include "script/script_api_common.h"
#include "script/script_hooks.h"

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
    if (actor && other && *(int *)(actor + 0xb7c) != *(int *)(other + 0xb7c)) return NULL;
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
                         void *callback, sh_patch_handle *patch)
{
    unsigned char before[5] = { 0xe8 }, after[5] = { 0xe8 };
    int32_t distance;
    void *relay = sh_near_call_relay(site->addr, callback, 0);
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
    return redirect_call(&site, factor, (void *)spawn_factor, &patch);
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
        if (!redirect_call(&site, equal, (void *)campaign_arc, arc)) goto fail;
    }
    return 1;
fail:
    while (n) {
        void **original = hooks[--n].original;
        if (*original && sh_uninstall_detour(*original)) *original = NULL;
    }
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
