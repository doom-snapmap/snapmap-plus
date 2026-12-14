/* Paired notifications must straddle the same native call. A site has one
 * trampoline regardless of which of its two hooks was registered first. */
#include "../../script_hook_sites.h"
#include "../render/script_api_combat.h"

#define WSITE(n) SH_API_SITE_WEAPON_##n
#define WH(n) SH_SCRIPT_HOOK_##n
#define WACTIVE(n) (sh_script_hook_active(WH(n)) && sh_script_on_owner_thread())

static void *we_field(void *p, unsigned off)
{
    return p ? *(void **)((uint8_t *)p + off) : NULL;
}

static int we_burning(void *actor, float *intensity, float *rate, void **source)
{
    uint8_t *gm = sh_entity_gamemgr();
    if (!gm || !actor) return 0;
    uint8_t *mgr = gm + SH_COMBAT_GM_FIRE_MGR;
    uint8_t *row = we_field(mgr, 0x48);
    int count = *(int *)(mgr + 0x50);
    for (int i = 0; row && i < count; ++i, row += 0x58) {
        if (we_field(row, 8) != actor) continue;
        if (intensity) *intensity = *(float *)(row + 0x40);
        if (rate) *rate = *(float *)(row + 0x44);
        if (source) *source = we_field(row, 0x28);
        return 1;
    }
    return 0;
}

typedef struct weapon_notice {
    void *actor, *object;
    const char *phase;
    int mode, force;
    float speed;
    int cancel;
} weapon_notice;

static int we_cancel(lua_State *L, int first, int n, void *raw)
{
    weapon_notice *ev = raw;
    if (n > 0 && lua_isboolean(L, first) && !lua_toboolean(L, first)) ev->cancel = 1;
    return ev->cancel;
}

static int push_weapon_notice(lua_State *L, void *raw)
{
    weapon_notice *ev = raw;
    sh_script_api_push_engine_entity(L, ev->actor);
    sh_weapon_push_object(L, ev->actor, ev->object, SH_API_KIND_WEAPON);
    if (ev->mode < 0) return 2;
    lua_pushinteger(L, ev->mode);
    if (ev->phase) lua_pushstring(L, ev->phase);
    else lua_pushboolean(L, ev->force);
    return 4;
}

static int we_notify(int hook, void *weapon, int mode, const char *phase, int force, int filter)
{
    if (!sh_script_hook_active(hook) || !sh_script_on_owner_thread()) return 1;
    void *player = we_field(weapon, 0x860); /* idWeapon.playerOwner.ptr */
    if (!player || sh_script_api_kind(player) != SH_SCRIPT_KIND_PLAYER) return 1;
    weapon_notice ev = {player, weapon, phase, mode, force};
    sh_script_hook_dispatch_on(hook, player, push_weapon_notice, filter ? we_cancel : NULL, &ev);
    return !ev.cancel;
}

static void we_think(void *w)
{
    typedef void (*fn)(void *);
    fn original = (fn)sh_hook_site_original(WSITE(WEAPON_THINK), w);
    we_notify(WH(WEAPON_THINK), w, -1, NULL, 0, 0);
    original(w);
}

static void we_alt(void *w, int mode, unsigned char force)
{
    typedef void (*fn)(void *, int, unsigned char);
    fn original = (fn)sh_hook_site_original(WSITE(WEAPON_ALT_FIRE), w);
    if (!we_notify(WH(BEFORE_WEAPON_ALT_FIRE), w, mode, NULL, force, 1)) return;
    original(w, mode, force);
    we_notify(WH(WEAPON_ALT_FIRE), w, mode, NULL, force, 0);
}

static void we_reload_start(void *w, void *ammo, unsigned char instant)
{
    typedef void (*fn)(void *, void *, unsigned char);
    fn original = (fn)sh_hook_site_original(WSITE(WEAPON_RELOAD_START), NULL);
    int mode = *(int *)((uint8_t *)w + SH_WEAPON_FIRE_MODE_OFF);
    original(w, ammo, instant);
    we_notify(WH(WEAPON_RELOAD), w, mode, "start", 0, 0);
}

static int push_pair(lua_State *L, void *raw)
{
    weapon_notice *ev = raw;
    sh_script_api_push_engine_entity(L, ev->actor);
    sh_script_api_push_engine_entity(L, ev->object);
    return 2;
}

static unsigned char we_pickup(void *component, void *actor)
{
    typedef unsigned char (*fn)(void *, void *);
    fn original = *(void ***)component == g_pickup_vtable ? pickup_activate :
                  (fn)sh_hook_site_original(WSITE(PICKUP), component);
    if ((!WACTIVE(BEFORE_PICKUP) && !WACTIVE(PICKUP)) || !actor ||
        sh_script_api_kind(actor) != SH_SCRIPT_KIND_PLAYER) return original(component, actor);
    weapon_notice ev = {actor, we_field(component, 0x10)};
    sh_script_hook_dispatch_on(WH(BEFORE_PICKUP), actor, push_pair, we_cancel, &ev);
    if (ev.cancel) return 0;
    sh_script_handle pickup = sh_script_api_handle_of(ev.object);
    unsigned char ok = original(component, actor);
    if (ok) {
        ev.object = sh_script_handle_entity(pickup);
        sh_script_hook_dispatch_on(WH(PICKUP), actor, push_pair, NULL, &ev);
    }
    return ok;
}

static int push_status(lua_State *L, void *raw)
{
    weapon_notice *ev = raw;
    sh_script_api_push_engine_entity(L, ev->actor);
    sh_weapon_push_object(L, ev->actor, ev->object, SH_API_KIND_STATUS_EFFECT);
    lua_pushstring(L, ev->phase);
    return 3;
}

static void we_status(void *fx, const char *phase)
{
    static __declspec(thread) void *current;
    if (!WACTIVE(STATUS_EFFECT) || current == fx) return;
    void *outer = current;
    current = fx;
    weapon_notice ev = {we_field(fx, 0x38), fx, phase};
    if (ev.actor) sh_script_hook_dispatch_on(WH(STATUS_EFFECT), ev.actor, push_status, NULL, &ev);
    current = outer;
}

static void we_apply(void *fx, void *owner, void *decl)
{
    typedef void (*fn)(void *, void *, void *);
    ((fn)sh_hook_site_original(WSITE(APPLY_EFFECT), NULL))(fx, owner, decl);
    we_status(fx, "apply");
}

static void we_remove(void *fx)
{
    typedef void (*fn)(void *);
    we_status(fx, "remove");
    ((fn)sh_hook_site_original(WSITE(REMOVE_EFFECT), NULL))(fx);
}

static int push_loot(lua_State *L, void *raw)
{
    push_pair(L, raw);
    lua_pushinteger(L, ((weapon_notice *)raw)->mode);
    return 3;
}

static int we_loot(void *component, void *killer, int reason)
{
    typedef int (*fn)(void *, void *, int);
    if (WACTIVE(BEFORE_LOOT_DROP)) {
        weapon_notice ev = {we_field(component, 0x10), killer, NULL, reason};
        sh_script_hook_dispatch_on(WH(BEFORE_LOOT_DROP), ev.actor, push_loot, we_cancel, &ev);
        if (ev.cancel) return 0;
    }
    return ((fn)sh_hook_site_original(WSITE(LOOT_DROP), NULL))(component, killer, reason);
}

static void we_explode(void *projectile, void *reason, uint8_t *trace)
{
    typedef void (*fn)(void *, void *, void *);
    if (WACTIVE(PROJECTILE_EXPLODE)) {
        const sh_script_engine *e = sh_script_api_engine();
        void *hit = trace && e && e->resolve ? e->resolve(*(uint32_t *)(trace + SH_COMBAT_TRACE_VICTIM_SID)) : NULL;
        weapon_notice ev = {projectile, hit};
        sh_script_hook_dispatch_on(WH(PROJECTILE_EXPLODE), projectile, push_pair, NULL, &ev);
    }
    ((fn)sh_hook_site_original(WSITE(PROJECTILE_EXPLODE), NULL))(projectile, reason, trace);
}

static int push_melee(lua_State *L, void *raw)
{
    weapon_notice *ev = raw;
    sh_script_api_push_engine_entity(L, ev->actor);
    lua_pushboolean(L, ev->force);
    return 2;
}

static void we_melee(void *hands, void *attack, unsigned char force)
{
    typedef void (*fn)(void *, void *, unsigned char);
    if (WACTIVE(BEFORE_MELEE)) {
        weapon_notice ev = {we_field(hands, 0x2b0), NULL, NULL, 0, force};
        sh_script_hook_dispatch_on(WH(BEFORE_MELEE), ev.actor, push_melee, we_cancel, &ev);
        if (ev.cancel) return;
    }
    ((fn)sh_hook_site_original(WSITE(MELEE), NULL))(hands, attack, force);
}

static int push_throw(lua_State *L, void *raw)
{
    weapon_notice *ev = raw;
    sh_script_api_push_engine_entity(L, ev->actor);
    sh_weapon_push_object(L, ev->actor, ev->object, SH_API_KIND_ITEM);
    lua_pushinteger(L, ev->mode);
    lua_pushnumber(L, ev->speed);
    return 4;
}

void sh_script_weapon_throw(void *hands, int slot, float speed)
{
    typedef void (*fn)(void *, int, float);
    void *held = hands_item_ptr(hands, slot);
    void *player = we_field(hands, SH_HANDS_OWNER_OFF);
    const char *item = NULL;
    int indexed = 0;
    if (WACTIVE(BEFORE_PLAYER_EQUIPMENT) || WACTIVE(PLAYER_EQUIPMENT)) {
        /* PickupEquipmentItem walks playerProps->validEquipmentList. */
        uint8_t *props = we_field(player, 0x3db50);
        if (props) {
            indexed = *(int *)(props + 0x648);
            item = we_field(we_field(held, 8), 8);
            if (sh_script_player_throw_event(player, item, indexed, 1)) return;
        }
    }
    if (WACTIVE(BEFORE_THROW_ITEM)) {
        weapon_notice ev = {player, we_field(held, 0x38), NULL, slot, 0, speed};
        sh_script_hook_dispatch_on(WH(BEFORE_THROW_ITEM), ev.actor, push_throw, we_cancel, &ev);
        if (ev.cancel) return;
    }
    ((fn)sh_hook_site_original(WSITE(THROW_ITEM), NULL))(hands, slot, speed);
    /* ThrowItem returns void and clears the hand only on completion. */
    if (item && !we_field(held, 8)) sh_script_player_throw_event(player, item, indexed, 0);
}


static __declspec(thread) int we_shot_depth;

static unsigned char we_hitscan(void *game, uint8_t *fp, int *result, int *secondary)
{
    typedef unsigned char (*fn)(void *, void *, int *, int *);
    fn original = (fn)sh_hook_site_original(WSITE(HITSCAN), NULL);
    if ((!WACTIVE(BEFORE_HITSCAN) && !WACTIVE(HITSCAN_SHOT)) || we_shot_depth >= 4)
        return original(game, fp, result, secondary);
    void *attacker = we_field(fp, 8);
    const char *weapon = sh_script_reflect_name_of(we_field(fp, 0xb0));
    const char *projectile = sh_script_reflect_name_of(we_field(fp, 0x138));
    ++we_shot_depth;
    if (!sh_weapon_shot(attacker, weapon, projectile, fp, -1)) {
        if (result) *result = 0;
        if (secondary) *secondary = 0;
        --we_shot_depth;
        return 0;
    }
    sh_script_handle owner = sh_script_api_handle_of(attacker);
    unsigned char ok = original(game, fp, result, secondary);
    if (ok) sh_weapon_shot(sh_script_handle_entity(owner), weapon, projectile, fp,
                           result && *result > 0 ? *result : 0);
    --we_shot_depth;
    return ok;
}

/* PlayFireSound calls soundWorld directly. Use the Windows function table
 * to identify that call even for a custom shader with an arbitrary name.
 * Animation sounds outside PlayFireSound use the weapon sound namespace. */
static uintptr_t we_fire_sound;
static __declspec(thread) int we_in_sound;

static int we_weapon_cue(const char *name, void *caller)
{
    DWORD64 base = 0;
    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry((DWORD64)caller, &base, NULL);
    if (f && base + f->BeginAddress == we_fire_sound) return 1;
    return name && (strstr(name, "weapons/") || strstr(name, "weapon/") ||
                    strstr(name, "wpn_") || strstr(name, "weapon_"));
}

typedef struct weapon_sound {
    void *player, *shader;
    const char *name;
    int cancel;
} weapon_sound;

static int push_weapon_sound(lua_State *L, void *raw)
{
    weapon_sound *s = raw;
    sh_script_api_push_engine_entity(L, s->player);
    sh_weapon_push_object(L, s->player, player_equipped_weapon(s->player), SH_API_KIND_WEAPON);
    lua_pushstring(L, s->name);
    return 3;
}

static int filter_weapon_sound(lua_State *L, int first, int n, void *raw)
{
    weapon_sound *s = raw;
    const sh_script_engine *e = sh_script_api_engine();
    if (n <= 0) return 0;
    if (lua_isboolean(L, first) && !lua_toboolean(L, first)) return s->cancel = 1;
    if (lua_type(L, first) == LUA_TSTRING) {
        const char *name = sh_script_check_name(L, first, "before_weapon_sound", 1, NULL);
        void *shader = e && e->decl ? e->decl("sound", name) : NULL;
        if (!shader) return sh_script_refuse(L, "before_weapon_sound needs a known sound declaration");
        s->shader = shader;
        s->name = sh_script_reflect_name_of(shader);
    }
    return 0;
}

static uint64_t *we_sound(void *world, uint64_t *out, const char *label, void *shader,
                          void *origin, void *axis, int emitter, void *params)
{
    typedef uint64_t *(*fn)(void *, uint64_t *, const char *, void *, void *, void *, int, void *);
    fn original = (fn)sh_hook_site_original(WSITE(WEAPON_SOUND), NULL);
    if (!we_in_sound && shader && emitter > 0 && WACTIVE(BEFORE_WEAPON_SOUND)) {
        const sh_script_engine *e = sh_script_api_engine();
        void *p = e && e->resolve && e->slot_spawn_id && e->slots && emitter <= e->slots()
                ? e->resolve(e->slot_spawn_id(emitter - 1)) : NULL;
        if (p && sh_script_api_kind(p) == SH_SCRIPT_KIND_PLAYER) {
            const char *name = sh_script_reflect_name_of(shader);
            if (name && we_weapon_cue(name, _ReturnAddress())) {
                weapon_sound s = {p, shader, name};
                we_in_sound = 1;
                sh_script_hook_dispatch_on(WH(BEFORE_WEAPON_SOUND), p, push_weapon_sound, filter_weapon_sound, &s);
                we_in_sound = 0;
                if (s.cancel) {
                    if (out) *out = 0;
                    return out;
                }
                shader = s.shader;
            }
        }
    }
    return original(world, out, label, shader, origin, axis, emitter, params);
}

typedef float (*we_damage_fn)(void *, void *, void *, void *, float, const float *, void *);
typedef struct weapon_hit {
    sh_script_handle victim, attacker, inflictor, redirect;
    const char *name;
    const float *dir;
    float scale, dealt;
    int cancel, after, gone;
    uint64_t view;
} weapon_hit;

static int we_push_hit(lua_State *L, void *raw)
{
    weapon_hit *h = raw;
    sh_script_push_entity(L, h->redirect ? h->redirect : h->victim);
    lua_newtable(L);
    sh_script_push_entity(L, h->attacker); lua_setfield(L, -2, "attacker");
    sh_script_push_entity(L, h->inflictor); lua_setfield(L, -2, "inflictor");
    lua_pushstring(L, h->name ? h->name : ""); lua_setfield(L, -2, "damage");
    lua_pushnumber(L, h->scale); lua_setfield(L, -2, "scale");
    if (h->dir) { sh_script_api_push_vec(L, h->dir); lua_setfield(L, -2, "direction"); }
    if (h->after) {
        lua_pushnumber(L, h->dealt); lua_setfield(L, -2, "dealt");
        lua_pushboolean(L, h->gone); lua_setfield(L, -2, "killed");
    }
    sh_weapon_damage_fields(L, h->view);
    return 2;
}

static int we_filter_hit(lua_State *L, int first, int n, void *raw)
{
    weapon_hit *h = raw;
    if (n <= 0) return 0;
    if (lua_isboolean(L, first) && !lua_toboolean(L, first)) return h->cancel = 1;
    double scale = h->scale;
    if (lua_type(L, first) == LUA_TNUMBER) scale *= lua_tonumber(L, first);
    if (lua_istable(L, first)) {
        lua_getfield(L, first, "cancel");
        h->cancel = lua_toboolean(L, -1);
        lua_pop(L, 1);
        if (h->cancel) return 1;
        lua_getfield(L, first, "scale");
        if (lua_isnumber(L, -1)) scale = lua_tonumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, first, "target");
        if (!lua_isnil(L, -1))
            h->redirect = (sh_script_handle)sh_script_check_entity(L, -1, "before_damage");
        lua_pop(L, 1);
    }
    if (!_finite(scale) || scale <= 0 || scale > FLT_MAX) return h->cancel = 1;
    h->scale = (float)scale;
    return 0;
}

#define FIRST_DAMAGE WSITE(DAMAGE_IDAFENTITY_CORPSE)
#define LAST_DAMAGE WSITE(DAMAGE_IDWORLDDESTRUCTIBLEENTITY)
static __declspec(thread) int we_damage_depth;

static float we_damage(void *victim, void *inflictor, void *attacker, void *parms,
                       float scale, const float *dir, void *trace)
{
    we_damage_fn original = NULL;
    for (unsigned i = FIRST_DAMAGE; !original && i <= LAST_DAMAGE; ++i)
        original = (we_damage_fn)sh_hook_site_original(i, victim);
    if (!original) return 0;
    if (we_damage_depth >= 4 || (!WACTIVE(BEFORE_DAMAGE) && !WACTIVE(AFTER_DAMAGE)))
        return original(victim, inflictor, attacker, parms, scale, dir, trace);
    weapon_hit h = {0};
    h.victim = sh_script_api_handle_of(victim);
    if (!h.victim) return original(victim, inflictor, attacker, parms, scale, dir, trace);
    h.inflictor = sh_script_api_handle_of(inflictor);
    h.attacker = sh_script_api_handle_of(attacker);
    h.name = sh_script_reflect_name_of(we_field(parms, SH_COMBAT_PARMS_DECL));
    h.dir = dir;
    h.scale = scale;
    ++we_damage_depth;
    if (WACTIVE(BEFORE_DAMAGE)) {
        h.view = sh_weapon_damage_begin(parms, trace);
        sh_script_hook_dispatch_on(WH(BEFORE_DAMAGE), victim, we_push_hit, we_filter_hit, &h);
        sh_weapon_damage_end(h.view);
    }
    if (!h.cancel && sh_script_handle_entity(h.victim) == victim) {
        void *target = h.redirect ? sh_script_handle_entity(h.redirect) : NULL;
        if (target && target != victim) {
            we_damage_fn slot = (we_damage_fn)(*(void ***)target)[SH_COMBAT_DAMAGE_VSLOT];
            h.dealt = slot(target, inflictor, attacker, parms, h.scale, dir, trace);
        } else {
            h.dealt = original(victim, inflictor, attacker, parms, h.scale, dir, trace);
            if (WACTIVE(AFTER_DAMAGE)) {
                /* A breakable may have disappeared during Damage. Deliver the
                 * saved handle without dereferencing the former subject. */
                void *live = sh_script_handle_entity(h.victim);
                h.gone = !live;
                h.after = 1;
                h.view = sh_weapon_damage_begin(parms, trace);
                sh_script_hook_dispatch_on(WH(AFTER_DAMAGE), live, we_push_hit, NULL, &h);
                sh_weapon_damage_end(h.view);
            }
        }
    }
    --we_damage_depth;
    return h.dealt;
}

static void we_install_reload(void);

typedef struct weapon_site {
    unsigned site;
    int hook;
    void *detour;
} weapon_site;
#define BIND(site, hook, fn) { WSITE(site), WH(hook), (void *)fn }
static const weapon_site we_sites[] = {
    BIND(WEAPON_THINK, WEAPON_THINK, we_think),
    BIND(WEAPON_ALT_FIRE, BEFORE_WEAPON_ALT_FIRE, we_alt),
    BIND(WEAPON_ALT_FIRE, WEAPON_ALT_FIRE, we_alt),
    BIND(WEAPON_RELOAD_START, WEAPON_RELOAD, we_reload_start),
    BIND(PICKUP, BEFORE_PICKUP, we_pickup),
    BIND(PICKUP, PICKUP, we_pickup),
    BIND(APPLY_EFFECT, STATUS_EFFECT, we_apply),
    BIND(REMOVE_EFFECT, STATUS_EFFECT, we_remove),
    BIND(LOOT_DROP, BEFORE_LOOT_DROP, we_loot),
    BIND(PROJECTILE_EXPLODE, PROJECTILE_EXPLODE, we_explode),
    BIND(MELEE, BEFORE_MELEE, we_melee),
    BIND(THROW_ITEM, BEFORE_THROW_ITEM, sh_script_weapon_throw),
    BIND(HITSCAN, BEFORE_HITSCAN, we_hitscan),
    BIND(HITSCAN, HITSCAN_SHOT, we_hitscan),
    BIND(WEAPON_SOUND, BEFORE_WEAPON_SOUND, we_sound)
};
#undef BIND

static const char *we_place(int kind)
{
    if (kind == WH(BEFORE_DAMAGE) || kind == WH(AFTER_DAMAGE)) {
        for (unsigned i = FIRST_DAMAGE; i <= LAST_DAMAGE; ++i) {
            if (!sh_hook_site_place_with(i, (void *)we_damage)) return sh_hook_site_why(i);
            sh_hook_site_use(i, kind);
        }
        return NULL;
    }
    if (kind == WH(WEAPON_RELOAD)) {
        we_install_reload();
        if (!g_tramp_reload) return "reload completion is unavailable";
    }
    if ((kind == WH(BEFORE_PICKUP) || kind == WH(PICKUP)) && !g_pickup_activate.placed)
        return "the weapon pickup adapter is unavailable";
    for (unsigned i = 0; i < sizeof we_sites / sizeof *we_sites; ++i) {
        const weapon_site *s = &we_sites[i];
        if (s->hook != kind) continue;
        if (!sh_hook_site_place_with(s->site, s->detour)) return sh_hook_site_why(s->site);
        sh_hook_site_use(s->site, kind);
    }
    return NULL;
}

static void we_install(const uint8_t *module_base)
{
    sig_result r;
    sh_weapon_objects o = {0};
    o.inventory = player_inventory;
    o.item = g_fn_inv_get_item;
    o.equipped = player_equipped_weapon;
    o.name = sh_script_reflect_name_of;
    o.burning = we_burning;
    if (sh_sig_resolve_id(module_base, SH_SIG_WeaponSetFireMode, &r) == SIG_OK)
        o.set_mode = (int (*)(void *, unsigned, unsigned char))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_WeaponSetChargePercent, &r) == SIG_OK)
        o.charge = (void (*)(void *, float))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_WeaponGiveFullCharge, &r) == SIG_OK)
        o.full = (void (*)(void *))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_WeaponDischargeCharge, &r) == SIG_OK)
        o.discharge = (void (*)(void *, unsigned char))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_StatusEffectAddStatusEffect, &r) == SIG_OK)
        o.add = (int (*)(void *, void *, int, unsigned char))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_StatusEffectAddOrRefresh, &r) == SIG_OK)
        o.refresh = (void (*)(void *, void *))r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_WeaponPlayFireSound, &r) == SIG_OK)
        we_fire_sound = (uintptr_t)r.addr;
    sh_weapon_objects_bind(&o);
    for (unsigned i = 0; i < sizeof we_sites / sizeof *we_sites; ++i) {
        sh_script_set_hook_place(we_sites[i].hook, we_place);
        sh_script_set_hook_idle(we_sites[i].hook, sh_hook_sites_idle);
    }
    sh_script_set_hook_place(WH(BEFORE_DAMAGE), we_place);
    sh_script_set_hook_idle(WH(BEFORE_DAMAGE), sh_hook_sites_idle);
    sh_script_set_hook_place(WH(AFTER_DAMAGE), we_place);
    sh_script_set_hook_idle(WH(AFTER_DAMAGE), sh_hook_sites_idle);
}
#undef LAST_DAMAGE
#undef FIRST_DAMAGE
#undef WSITE
#undef WH
#undef WACTIVE
