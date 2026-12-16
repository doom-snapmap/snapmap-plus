/* Build 13954591. Only read live actors and the machines they currently name. */
#include "script_api_ai_internal.h"
#include "ai_target.h"
#include "../../script_api_common.h"
#include "../../script_internal.h"
#include <math.h>
#include <string.h>
#ifndef SH_SCRIPT_PURE
#include "../../../entity.h"
#endif

#define AT(t, p, off) (*(t *)((uint8_t *)(p) + (off)))
static sh_ai_event_host events;
#ifdef SH_SCRIPT_PURE
void sh_ai_event_set_host(const sh_ai_event_host *ops) { events = *ops; }
#endif

static int none(lua_State *L) { lua_pushnil(L); return 1; }

static void *demon(lua_State *L, const char *name)
{
    void *d = sh_script_api_entity(L, 1, name, NULL);
    return d && sh_script_api_kind(d) == SH_SCRIPT_KIND_AI ? d : NULL;
}

static int l_eye_position(lua_State *L)
{
    typedef float *(*eye_fn)(void *, float *);
    void *d = demon(L, "eye_position");
    eye_fn get = d ? (eye_fn)sh_ai_vfn(d, 346 * 8) : NULL;
    float eye[3];
    if (!get) return none(L);
    __try {
        if (!get(d, eye)) return none(L);
    } __except (sh_ai_av_only(GetExceptionCode())) { return none(L); }
    sh_script_api_push_vec(L, eye);
    return 1;
}

static int l_disposition(lua_State *L)
{
    typedef uint8_t (*test_fn)(void *, void *);
    typedef void *(*faction_fn)(void *);
    void *d = demon(L, "disposition"), *other = sh_script_api_entity(L, 2, "disposition", NULL);
    const sh_script_engine *e = sh_script_api_engine();
    int enemy, hostile, available = 1;
    test_fn team;
    faction_fn df, of;
    if (!d || !other) return none(L);
    if (sh_script_api_kind(other) != SH_SCRIPT_KIND_PLAYER && sh_script_api_kind(other) != SH_SCRIPT_KIND_AI &&
        !(e && e->is_class && e->is_class(other, "idActor"))) return none(L);
    df = (faction_fn)sh_ai_vfn(d, 222 * 8);
    of = (faction_fn)sh_ai_vfn(other, 222 * 8);
    team = (test_fn)sh_ai_vfn(d, 189 * 8);
    if (!events.faction_relation || !df || !of || !team) return none(L);
    __try {
        void *f1 = df(d), *f2 = of(other);
        int rel = (f1 && f2) ? events.faction_relation(f1, f2) : -1;
        enemy = team(d, other);
        hostile = (rel >= 0 && rel < 3);
        int kind = sh_script_api_kind(other);
        if (kind == SH_SCRIPT_KIND_PLAYER || kind == SH_SCRIPT_KIND_AI)
            available = sh_ai_target_live(other, kind == SH_SCRIPT_KIND_PLAYER);
    } __except (sh_ai_av_only(GetExceptionCode())) { return none(L); }
    lua_pushstring(L, enemy ? "hostile" : "friendly");
    lua_pushboolean(L, hostile);
    lua_pushboolean(L, available);
    return 3;
}

static const char *cycle(int value)
{
    static const char *const names[] = {
        "UNKNOWN", "RELAXED", "SEARCH", "COMBAT", "PAIN", "DYING",
        "DEAD", "ANIMATE", "AVOID", "CONTROLLED", "ERROR"
    };
    return names[(unsigned)value < sizeof names / sizeof names[0] ? value : 0];
}

static const char *state_at(void *fsm, size_t field)
{
    return sh_ai_state_name_of(AT(uint8_t *, fsm, field), 0x30, 0x50);
}

/* Both the behavior and action managers inherit idFSMManager. */
static int push_machines(lua_State *L, uint8_t *manager)
{
    void **machines = AT(void **, manager, 0x50);
    int n = AT(int, manager, 0x58);
    if (n < 0 || n > AT(int, manager, 0x5c) || (n && !machines)) return 0;
    for (int i = 0; i < n; ++i) {
        void *fsm = machines[i];
        const char *name = fsm ? AT(const char *, fsm, 0x58) : NULL;
        const char *state = name && *name ? state_at(fsm, 0x60) : NULL;
        if (state) { lua_pushstring(L, state); lua_setfield(L, -2, name); }
    }
    return 1;
}

static int l_state(lua_State *L)
{
    const char *wanted = luaL_optstring(L, 2, NULL);
    void *d = demon(L, "state");
    if (!d) return none(L);
    lua_newtable(L);
    __try {
        if (!push_machines(L, (uint8_t *)d + 0x123b8) || !push_machines(L, (uint8_t *)d + 0x12430)) return none(L);
        lua_pushstring(L, cycle(AT(int, d, SH_AI_OFF_ALERT_CYCLE)));
        lua_setfield(L, -2, "alert_cycle");
    } __except (sh_ai_av_only(GetExceptionCode())) { return none(L); }
    if (wanted) lua_getfield(L, -1, wanted);
    return 1;
}

/* Entity.state is reserved for the script's own table by the runtime.
 * Keep its identity and contents. Lua passes the table before the receiver
 * for d:state(), which lets the same value also answer a machine query. */
static int call_state(lua_State *L)
{
    lua_remove(L, 1);
    return l_state(L);
}

static int entity_index(lua_State *L)
{
    if (lua_type(L, 2) == LUA_TSTRING && !strcmp(lua_tostring(L, 2), "state")) {
        lua_getiuservalue(L, 1, 1);
        if (lua_istable(L, -1) && demon(L, "state")) {
            if (lua_getmetatable(L, -1)) lua_pop(L, 1);
            else {
                lua_createtable(L, 0, 2);
                lua_pushcfunction(L, call_state);
                lua_setfield(L, -2, "__call");
                lua_pushboolean(L, 0);
                lua_setfield(L, -2, "__metatable");
                lua_setmetatable(L, -2);
            }
        }
        return 1;
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, 2, 1);
    return 1;
}

static void open_machine_query(lua_State *L)
{
    luaL_getmetatable(L, SHS_MT_ENTITY);
    lua_getfield(L, -1, "__index");
    lua_pushcclosure(L, entity_index, 1);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
}

static const char *preset(const char *kind)
{
    if (!strcmp(kind, "sound")) return "base/misc/sound_512_1_1";
    if (!strcmp(kind, "sight")) return "base/misc/investigate";
    if (!strcmp(kind, "damage")) return "base/delayedvo/injured";
    if (!strcmp(kind, "voice")) return "base/voice/enemysighted";
    return kind;
}

static double magnitude(lua_State *L, int opts, const char *key, double fallback)
{
    double v;
    if (!lua_istable(L, opts)) return fallback;
    lua_getfield(L, opts, key);
    if (lua_isnil(L, -1)) { lua_pop(L, 1); return fallback; }
    v = sh_script_api_check_number(L, -1, "send_stimulus", key);
    lua_pop(L, 1);
    if (v < 0) sh_script_refuse(L, "send_stimulus needs a nonnegative %s", key);
    return v;
}

static void *participant(lua_State *L, int opts, const char *key, void *fallback)
{
    void *p;
    if (!lua_istable(L, opts)) return fallback;
    lua_getfield(L, opts, key);
    p = lua_isnil(L, -1) ? fallback : sh_script_api_entity(L, lua_gettop(L), "send_stimulus", NULL);
    lua_pop(L, 1);
    return p;
}

/* ReceiveAIEvent stores a handle for the next AI tick. A temporary object
 * would leave a dangling handle. Leave accepted events to the manager and
 * return rejected ones to its pool. Never edit a shared declaration. */
static int deliver(void *d, void *decl, void *source, void *instigator, const float *origin)
{
    typedef void (*receive_fn)(void *, void *);
    receive_fn receive = (receive_fn)sh_ai_vfn(d, 215 * 8);
    uint8_t *game = events.game ? events.game() : NULL;
    int now, id = -1;
    if (!game || !receive || !events.create || !events.resolve || !events.remove || !sh_script_api_now_ms(&now)) return 0;
    __try {
        void *manager = game + 0x29a1e0;
        uint8_t *event;
        int n, *ids;
        if (AT(int, decl, 0x74) < 0) return 0;
        events.create(manager, &id, decl, now, source, instigator, origin, 0);
        if (id == -1) return 0;
        event = events.resolve(manager, &id);
        if (event && AT(int, event, 0x74) == id) {
            AT(uint8_t, event, 0x10) = 0; /* direct recipient only */
            memcpy(event + 0x58, origin, 12);
            memcpy(event + 0x64, origin, 12);
            receive(d, event);
            n = AT(int, d, 0x22298);
            ids = AT(int *, d, 0x22290);
            if (ids && n <= AT(int, d, 0x2229c))
                for (int i = 0; i < n; ++i) if (ids[i] == id) return 1;
        }
        events.remove(manager, &id);
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return 0;
}

static int l_send_stimulus(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *d = demon(L, "send_stimulus"), *decl, *source, *instigator;
    int opts = lua_istable(L, 2) ? 2 : 3, explicit_origin = 0, ok = 0;
    const char *kind;
    double radius, volume;
    float origin[3], pos[3];
    if (!lua_isnoneornil(L, opts)) luaL_checktype(L, opts, LUA_TTABLE);
    if (opts == 2) {
        lua_getfield(L, 2, "kind");
        kind = luaL_optstring(L, -1, "sound");
    } else kind = luaL_checkstring(L, 2);
    radius = magnitude(L, opts, "radius", -1);
    volume = magnitude(L, opts, "volume", 1);
    source = participant(L, opts, "source", d);
    instigator = participant(L, opts, "instigator", source);
    if (!d || !source || !instigator || !volume || !e || !e->origin) goto done;
    if (lua_istable(L, opts)) {
        lua_getfield(L, opts, "origin");
        explicit_origin = !lua_isnil(L, -1);
        if (explicit_origin && !sh_script_api_check_point(L, lua_gettop(L), "send_stimulus", "origin", origin)) goto done;
        lua_pop(L, 1);
    }
    if (!explicit_origin && !e->origin(source, origin)) goto done;
    decl = sh_script_decl_find("aiEvent", preset(kind));
    if (!decl) goto done;
    if (radius >= 0 || volume != 1) {
        double distance = 0;
        if (!e->origin(d, pos)) goto done;
        if (radius < 0) radius = AT(float, decl, 0x88);
        for (int i = 0; i < 3; ++i) distance += (pos[i] - origin[i]) * (pos[i] - origin[i]);
        if (sqrt(distance) > radius * volume) goto done;
    }
    ok = deliver(d, decl, source, instigator, origin);
done:
    lua_pushboolean(L, ok);
    return 1;
}

#include "script_api_ai_perception.gen.h"

int sh_ai_perception_register(const uint8_t *base)
{
#ifndef SH_SCRIPT_PURE
    sig_result r;
    events.game = sh_entity_gamemgr;
    if (sh_sig_resolve_id(base, SH_SIG_AiEventCreate, &r) == SIG_OK) events.create = (void *)r.addr;
    if (sh_sig_resolve_id(base, SH_SIG_AiEventById, &r) == SIG_OK) events.resolve = (void *)r.addr;
    if (sh_sig_resolve_id(base, SH_SIG_AiEventRemove, &r) == SIG_OK) events.remove = (void *)r.addr;
    if (sh_sig_resolve_id(base, SH_SIG_AiFactionRelation, &r) == SIG_OK) events.faction_relation = (void *)r.addr;
#else
    (void)base;
#endif
    sh_script_api_add_opener(open_machine_query);
    return sh_script_api_add_rows(k_api_ai_perception, K_API_AI_PERCEPTION_COUNT);
}

/* Convert native arguments into script values while the hook frame is live.
 * Entity references are resolved by spawn ID, including the generation. */
static void push_reference(lua_State *L, void *base, size_t off)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t id = base ? AT(uint32_t, base, off) : SH_SCRIPT_SPAWN_ID_NONE;
    sh_script_api_push_engine_entity(L, e && e->resolve && id != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(id) : NULL);
}

int sh_ai_push_enemy(lua_State *L, void *raw)
{
    site_ai_enemy *f = raw;
    sh_script_api_push_engine_entity(L, f->p0);
    sh_script_api_push_engine_entity(L, f->p1);
    push_reference(L, f->p0, SH_AI_OFF_ENEMY);
    lua_pushinteger(L, f->p2);
    lua_pushboolean(L, f->p3);
    return 5;
}

int sh_ai_push_alert(lua_State *L, void *raw)
{
    site_ai_alert *f = raw;
    sh_script_api_push_engine_entity(L, f->p0);
    lua_pushliteral(L, "alert_cycle");
    lua_pushstring(L, cycle(f->p1));
    lua_pushstring(L, cycle(AT(int, f->p0, SH_AI_OFF_ALERT_CYCLE)));
    return 4;
}

int sh_ai_push_transition(lua_State *L, void *raw)
{
    site_ai_transition *f = raw;
    void *manager = AT(void *, f->p0, 0x30);
    void *owner = manager ? AT(void *, manager, 0x38) : NULL;
    const char *name = AT(const char *, f->p0, 0x58);
    const char *state = state_at(f->p0, 0x60);
    sh_script_api_push_engine_entity(L, owner);
    lua_pushstring(L, name ? name : "");
    lua_pushstring(L, state ? state : "");
    lua_pushstring(L, state_at(f->p0, 0x6bd0));
    return 4;
}

int sh_ai_push_stimulus(lua_State *L, void *raw)
{
    site_ai_stimulus *f = raw;
    const float zero[3] = {0};
    void *decl = f->p1 ? AT(void *, f->p1, 8) : NULL;
    const char *name = decl ? AT(const char *, decl, 8) : NULL;
    sh_script_api_push_engine_entity(L, f->p0);
    lua_pushstring(L, name ? name : "");
    sh_script_api_push_vec(L, f->p1 ? (float *)((uint8_t *)f->p1 + 0x58) : zero);
    push_reference(L, f->p1, 0x18);
    push_reference(L, f->p1, 0x38);
    return 5;
}
