/* script_api_common.c -- see script_api_common.h. The pure part (argument checks, entity objects, events through the
 * engine table, the animation observer) builds alone with SH_SCRIPT_PURE for the tests; the engine part fills the
 * engine table. */
#include <windows.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../common/text.h"
#include "script_api_common.h"
#include "animation_sample.h"
#include "../pose_driver.h"
#include "script_hooks.h"
#include "api/anim/script_pose.h"

static sh_script_engine g_engine;
static int g_have_engine;

void sh_script_api_set_engine(const sh_script_engine *engine)
{
    if (engine) {
        g_engine = *engine;
        g_have_engine = 1;
    } else {
        memset(&g_engine, 0, sizeof g_engine);
        g_have_engine = 0;
    }
}

const sh_script_engine *sh_script_api_engine(void)
{
    return g_have_engine ? &g_engine : NULL;
}

/* The same registered declaration lookup is available to native presentation on clients. */
void *sh_script_registered_table(const char *name)
{
    return g_have_engine && g_engine.decl ? g_engine.decl("table", name) : NULL;
}

#define ENG(fn) (g_have_engine && g_engine.fn)

int sh_script_api_now_ms(int *ms)
{
    return ENG(game_time_ms) ? g_engine.game_time_ms(ms) : 0;
}

int sh_script_api_ground_trace(int (*trace)(const float from[3], const float to[3], uint32_t ignore_spawn_id,
                                            sh_script_trace *out),
                               const float pos[3], float out[3])
{
    float from[3], to[3];
    sh_script_trace t;
    if (!trace || !pos || !out) return 0;
    from[0] = to[0] = pos[0];
    from[1] = to[1] = pos[1];
    from[2] = pos[2] + SH_SCRIPT_GROUND_ABOVE;
    to[2] = pos[2] - SH_SCRIPT_GROUND_DEPTH;
    memset(&t, 0, sizeof t);
    if (!trace(from, to, SH_SCRIPT_SPAWN_ID_NONE, &t)) return 0;
    if (!(t.fraction < 1.0f) || t.normal[2] < SH_SCRIPT_GROUND_FLAT) return 0;
    out[0] = t.end[0];
    out[1] = t.end[1];
    out[2] = t.end[2];
    return 1;
}

int sh_script_skel_joint_index(const uint8_t *skeleton, int16_t global_handle)
{
    unsigned count, i;
    uint16_t table_offset;
    const int16_t *handles;
    if (!skeleton || global_handle < 0) return -1;
    count = *(const uint16_t *)(skeleton + 2);
    if (!count || count > 256) return -1;
    table_offset = *(const uint16_t *)(skeleton + 0xE);
    handles = (const int16_t *)(skeleton + table_offset);
    for (i = 0; i < count; i++) {
        if (handles[i] == global_handle) return (int)i;
    }
    return -1;
}

static int handle_kind(uint64_t handle);
static const char *handle_class(uint64_t handle);
static int subject_is_a(void *ent, const char *engine_class);
static int subject_def_is(void *ent, const char *def);
static uint64_t subject_handle_of(void *ent);
static void *subject_entity_of(uint64_t handle);
static const sh_script_subject_ops k_subject_ops = { subject_is_a, subject_def_is, subject_handle_of, subject_entity_of };

void sh_script_api_register(void)
{
    static int done;
    if (done) return;
    done = 1;
    sh_script_set_kind_ops(handle_kind, handle_class);
    sh_script_set_subject_ops(&k_subject_ops);
    sh_script_api_entity_register();
    sh_script_api_world_register();
    sh_script_pose_register();
}

static void *resolve_handle(sh_script_handle h)
{
    void *ent;
    if (!h) return NULL;
    ent = sh_script_handle_entity(h);
    if (ent) return ent;
    /* Recorded but not yet delivered (this frame's spawn): the handle table
     * answers only live entries, so ask the engine for its spawn id. */
    if (sh_script_handle_known(h) && ENG(resolve)) {
        uint32_t id = sh_script_handle_spawn_id(h);
        if (id != SH_SCRIPT_SPAWN_ID_NONE) return g_engine.resolve(id);
    }
    return NULL;
}

void *sh_script_api_entity(lua_State *L, int arg, const char *call, sh_script_handle *h)
{
    uint64_t handle = sh_script_check_entity(L, arg, call);
    if (h) *h = (sh_script_handle)handle;
    if (!handle || handle > 0xFFFFFFFFull) return NULL;
    return resolve_handle((sh_script_handle)handle);
}

int sh_script_api_owns(lua_State *L, sh_script_handle h)
{
    if (!h) return 0;
    if (sh_script_owns_entity(L, h)) return 1;
    if (sh_script_realm() == SH_API_REALM_CLIENT && ENG(def_name)) {
        void *ent = resolve_handle(h);
        const char *salt = sh_script_salt(L);
        char def[512];
        size_t slen = salt ? strlen(salt) : 0;
        if (ent && slen > 0 && g_engine.def_name(ent, def, sizeof def) &&
            _strnicmp(def, "mods/", 5) == 0 &&
            _strnicmp(def + 5, salt, slen) == 0 &&
            def[5 + slen] == '/')
            return 1;
    }
    return 0;
}

sh_script_handle sh_script_api_handle_of(void *ent)
{
    uint32_t id;
    sh_script_handle h;
    if (!ent || !ENG(spawn_id)) return 0;
    id = g_engine.spawn_id(ent);
    if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) return 0;
    h = sh_script_handles_find(id, NULL);
    return h ? h : sh_script_handles_ref(id);
}

void sh_script_api_push_engine_entity(lua_State *L, void *ent)
{
    sh_script_handle h = sh_script_api_handle_of(ent);
    if (h) sh_script_push_entity(L, h);
    else lua_pushnil(L);
}

void *sh_script_api_local_player_ex(int *out_supported)
{
    int sup = ENG(local_player) ? 1 : 0;
    if (out_supported) *out_supported = sup;
    return sup ? g_engine.local_player() : NULL;
}

void *sh_script_api_local_player(void)
{
    return ENG(local_player) ? g_engine.local_player() : NULL;
}

int sh_script_api_kind(void *ent)
{
    if (!ent) return SH_SCRIPT_KIND_GONE;
    return ENG(kind) ? g_engine.kind(ent) : SH_SCRIPT_KIND_OTHER;
}

static uintptr_t g_vt_demon_custom;

void sh_script_api_register_demon_vtable(const void *vt)
{
    g_vt_demon_custom = (uintptr_t)vt;
}

static sh_script_player_vel_get_fn g_player_vel_get;
static sh_script_player_vel_set_fn g_player_vel_set;

/* The kind of each engine class, by the vtable that names its most derived class: worked out once per class (O(K)
 * is_class checks), then one probe. The game has 7,295 reflected classes; the table holds them all. Game thread,
 * and the dispatch threads through the subject ops: a slot is published with its vtable last. */
#define VT_CACHE_SLOTS 8192u
typedef struct { volatile uintptr_t vt; int kind; const char *cls; } vt_entry;
static vt_entry g_vt_cache[VT_CACHE_SLOTS];
static volatile LONG g_vt_cache_used;

static vt_entry *vt_probe(uintptr_t vt, int add)
{
    unsigned i = (unsigned)((vt >> 3) * 0x9E3779B1u) & (VT_CACHE_SLOTS - 1), n;
    for (n = 0; n < VT_CACHE_SLOTS; n++, i = (i + 1) & (VT_CACHE_SLOTS - 1)) {
        uintptr_t have = g_vt_cache[i].vt;
        if (have == vt) return &g_vt_cache[i];
        if (!have) {
            if (!add || InterlockedIncrement(&g_vt_cache_used) >= (LONG)(VT_CACHE_SLOTS - 1)) return NULL;
            return &g_vt_cache[i];
        }
    }
    return NULL;
}

static int kind_by_class(void *ent)
{
    int k, best = -1, depth = -1;
    for (k = 0; k < SH_API_KIND_COUNT; k++) {
        int d = 0, p, root = k, is;
        if (SH_API_KINDS[k].engine_class == NULL) continue;
        for (p = SH_API_KINDS[k].parent; p >= 0; p = SH_API_KINDS[p].parent) { d++; root = p; }
        if (d <= depth || root != SH_API_KIND_ENTITY) continue;   /* a kind that is not an entity names no entity */
        is = g_engine.is_class(ent, SH_API_KINDS[k].engine_class);
        if (is < 0) return -2;
        if (is) { best = k; depth = d; }
    }
    return best;
}

int sh_script_api_handle_kind(void *ent)
{
    uintptr_t vt;
    vt_entry *slot;
    int kind;
    if (!ent || !ENG(is_class)) return -1;
    vt = ENG(vtable_of) ? (uintptr_t)g_engine.vtable_of(ent) : 0;
    if (vt && (slot = vt_probe(vt, 0)) != NULL && slot->vt == vt) return slot->kind;
    kind = kind_by_class(ent);
    if (kind == -2) return -1;                           /* unreadable now: ask again later */
    if (vt && (slot = vt_probe(vt, 1)) != NULL && !slot->vt) {
        slot->kind = kind;
        slot->cls = ENG(class_name) ? g_engine.class_name(ent) : NULL;
        MemoryBarrier();
        slot->vt = vt;
    }
    return kind;
}

/* The engine object behind any handle at `arg` and its reflected class: an entity, or a handle of another kind by
 * its owner. Raises for a value that is no handle; NULL when its object is gone (the stale case). */
void *sh_script_api_object(lua_State *L, int arg, const char *call, const char **class_name)
{
    int kind = -1;
    uint64_t key = 0;
    int what = sh_script_handle_at(L, arg, &kind, &key);
    if (class_name) *class_name = NULL;
    if (what == 1) {
        void *ent = key && key <= 0xFFFFFFFFull ? resolve_handle((sh_script_handle)key) : NULL;
        if (ent && class_name) *class_name = ENG(class_name) ? g_engine.class_name(ent) : NULL;
        return ent;
    }
    if (what == 2) return sh_script_handle_object(kind, key, class_name);
    sh_script_refuse(L, "\"%s\" needs a handle here, got %s", call ? call : "this call",
                     lua_isnoneornil(L, arg) ? "nothing" : luaL_typename(L, arg));
    return NULL;
}

/* Co-op: an entityDef that create_decl made exists only on this machine, so it may not define an entity while
 * another machine plays the map. The generic decl route answers which decls it made. */
static int (*g_decl_created)(const void *decl);

void sh_script_api_set_decl_created(int (*created)(const void *decl)) { g_decl_created = created; }

const char *sh_script_api_spawn_refusal(const void *def_decl)
{
    if (!def_decl || !g_decl_created) return NULL;
    if (sh_script_realm() != SH_API_REALM_CLIENT && sh_script_remote_peers() <= 0) return NULL;
    return g_decl_created(def_decl)
        ? "a decl made by create_decl cannot define an entity in co-op; put it in the mod's entities folder" : NULL;
}

/* The subject ops of the hook dispatcher (sh_script_set_subject_ops). */
static int subject_is_a(void *ent, const char *engine_class)
{
    uintptr_t vt;
    vt_entry *slot;
    if (!ent || !engine_class || !ENG(is_class)) return 0;
    vt = ENG(vtable_of) ? (uintptr_t)g_engine.vtable_of(ent) : 0;
    if (vt && (slot = vt_probe(vt, 0)) != NULL && slot->vt == vt && slot->cls && !strcmp(slot->cls, engine_class))
        return 1;
    return g_engine.is_class(ent, engine_class) == 1;
}

/* The entity's entityDef is `def`, or inherits it: its decl, then each decl's inherit (the parse's interned name at
 * +0x58), at most 16 deep. */
static int subject_def_is(void *ent, const char *def)
{
    char name[256];
    int depth;
    void *decl;
    if (!ent || !def || !ENG(def_name)) return 0;
    if (!g_engine.def_name(ent, name, sizeof name)) return 0;
    if (!_stricmp(name, def)) return 1;
    if (!ENG(decl) || !ENG(decl_inherit)) return 0;
    decl = ENG(entity_def) ? g_engine.entity_def(ent) : NULL;
    for (depth = 0; decl && depth < 16; depth++) {
        if (!g_engine.decl_inherit(decl, name, sizeof name) || !name[0]) return 0;
        if (!_stricmp(name, def)) return 1;
        decl = g_engine.decl("entityDef", name);
    }
    return 0;
}

static uint64_t subject_handle_of(void *ent)
{
    uint32_t id;
    if (!ent || !ENG(spawn_id)) return 0;
    id = g_engine.spawn_id(ent);
    if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) return 0;
    return sh_script_handles_find(id, NULL);
}

static void *subject_entity_of(uint64_t handle)
{
    return handle && handle <= 0xFFFFFFFFull ? resolve_handle((sh_script_handle)handle) : NULL;
}

/* The runtime's typed-handle questions (sh_script_set_kind_ops), answered from the handle's entity. */
static int handle_kind(uint64_t handle)
{
    return handle && handle <= 0xFFFFFFFFull ? sh_script_api_handle_kind(resolve_handle((sh_script_handle)handle)) : -1;
}

static const char *handle_class(uint64_t handle)
{
    void *ent = handle && handle <= 0xFFFFFFFFull ? resolve_handle((sh_script_handle)handle) : NULL;
    return ent && ENG(class_name) ? g_engine.class_name(ent) : NULL;
}

void sh_script_api_set_player_velocity(sh_script_player_vel_get_fn get_fn, sh_script_player_vel_set_fn set_fn)
{
    g_player_vel_get = get_fn;
    g_player_vel_set = set_fn;
}

int sh_script_api_player_get_velocity(void *player, float out[3])
{
    return (player && out && g_player_vel_get) ? g_player_vel_get(player, out) : 0;
}

int sh_script_api_player_set_velocity(void *player, const float vel[3])
{
    return (player && vel && g_player_vel_set) ? g_player_vel_set(player, vel) : 0;
}

static sh_script_net_send_mods_fn   g_net_send_mods;
static sh_script_net_peer_mods_fn   g_net_peer_mods;
static sh_script_net_player_peer_fn g_net_player_peer;
static sh_script_net_ensure_recv_fn g_net_ensure_recv;

void sh_script_api_set_net_input_mods(sh_script_net_send_mods_fn send_fn,
                                      sh_script_net_peer_mods_fn peer_mods_fn,
                                      sh_script_net_player_peer_fn player_peer_fn,
                                      sh_script_net_ensure_recv_fn ensure_recv_fn)
{
    g_net_send_mods   = send_fn;
    g_net_peer_mods   = peer_mods_fn;
    g_net_player_peer = player_peer_fn;
    g_net_ensure_recv = ensure_recv_fn;
}

int sh_script_api_net_send_input_mods(uint8_t mod_mask)
{
    return g_net_send_mods ? g_net_send_mods(mod_mask) : 0;
}

int sh_script_api_net_remote_input_mods(void *player, uint8_t *out_mask)
{
    int peer;
    if (out_mask) *out_mask = 0;
    if (!player || !g_net_player_peer || !g_net_peer_mods) return 0;
    peer = g_net_player_peer(player);
    if (peer < 0) return 0;
    if (out_mask) *out_mask = g_net_peer_mods(peer);
    return 1;
}

void sh_script_api_net_ensure_recv(void)
{
    if (g_net_ensure_recv) g_net_ensure_recv();
}

static const char *type_words(lua_State *L, int arg)
{
    if (lua_isnoneornil(L, arg)) return "nothing";
    if (luaL_testudata(L, arg, "entity")) return "an entity";
    switch (lua_type(L, arg)) {
    case LUA_TNUMBER: return "a number";
    case LUA_TSTRING: return "text";
    case LUA_TBOOLEAN: return "true or false";
    case LUA_TTABLE: return "a table";
    case LUA_TFUNCTION: return "a function";
    default: return luaL_typename(L, arg);
    }
}

/* Field `key` (else index `index`) of the table at arg as a finite number. */
static int vec_part(lua_State *L, int arg, const char *key, int index, float *out)
{
    int ok;
    double v;
    lua_getfield(L, arg, key);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_rawgeti(L, arg, index);
    }
    ok = lua_type(L, -1) == LUA_TNUMBER;
    v = ok ? lua_tonumber(L, -1) : 0;
    lua_pop(L, 1);
    if (!ok || v != v || v > 1e9 || v < -1e9) return 0;
    *out = (float)v;
    return 1;
}

void sh_script_api_check_vec(lua_State *L, int arg, const char *call, const char *what, float out[3])
{
    arg = lua_absindex(L, arg);
    if (lua_type(L, arg) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs %s (a position with x, y and z), got %s", call, what, type_words(L, arg));
    if (!vec_part(L, arg, "x", 1, &out[0]) || !vec_part(L, arg, "y", 2, &out[1]) || !vec_part(L, arg, "z", 3, &out[2]))
        sh_script_refuse(L, "\"%s\" needs %s with x, y and z as numbers; one of them is missing or not a number",
                         call, what);
}

int sh_script_api_opt_vec(lua_State *L, int arg, const char *call, const char *what, float out[3])
{
    if (lua_isnoneornil(L, arg)) return 0;
    sh_script_api_check_vec(L, arg, call, what, out);
    return 1;
}

int sh_script_api_check_point(lua_State *L, int arg, const char *call, const char *what, float out[3])
{
    if (luaL_testudata(L, arg, "entity")) {
        void *ent = sh_script_api_entity(L, arg, call, NULL);
        return ent && ENG(origin) && g_engine.origin(ent, out);
    }
    if (lua_type(L, arg) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs %s (an entity, or a position with x, y and z), got %s", call, what,
                         type_words(L, arg));
    sh_script_api_check_vec(L, arg, call, what, out);
    return 1;
}

double sh_script_api_check_number(lua_State *L, int arg, const char *call, const char *what)
{
    double v;
    if (lua_type(L, arg) != LUA_TNUMBER)
        sh_script_refuse(L, "\"%s\" needs %s as a number, got %s", call, what, type_words(L, arg));
    v = lua_tonumber(L, arg);
    if (v != v || v > 1e18 || v < -1e18)
        sh_script_refuse(L, "\"%s\" needs %s as an ordinary number, not infinity or nan", call, what);
    return v;
}

int sh_script_api_opt_number(lua_State *L, int arg, const char *call, const char *what, double *out)
{
    if (lua_isnoneornil(L, arg)) return 0;
    *out = sh_script_api_check_number(L, arg, call, what);
    return 1;
}

const char *sh_script_api_check_text(lua_State *L, int arg, const char *call, const char *what, size_t max_len)
{
    size_t n;
    const char *s;
    if (lua_type(L, arg) != LUA_TSTRING)
        sh_script_refuse(L, "\"%s\" needs %s as text, got %s", call, what, type_words(L, arg));
    s = lua_tolstring(L, arg, &n);
    if (n == 0) sh_script_refuse(L, "\"%s\" needs %s, got empty text", call, what);
    if (n > max_len) sh_script_refuse(L, "\"%s\" was given %s longer than %u characters", call, what, (unsigned)max_len);
    if (strlen(s) != n) sh_script_refuse(L, "\"%s\" was given %s with a zero byte in it", call, what);
    return s;
}

#include "api/physics/vec3.h"

void sh_script_api_push_vec(lua_State *L, const float v[3])
{
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, v[0]); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v[1]); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v[2]); lua_setfield(L, -2, "z");
    vec_metatable(L);
}

sh_script_earg sh_script_earg_int(int v)
{
    sh_script_earg a;
    memset(&a, 0, sizeof a);
    a.type = 'i';
    a.i = v;
    return a;
}

sh_script_earg sh_script_earg_float(float v)
{
    sh_script_earg a;
    memset(&a, 0, sizeof a);
    a.type = 'f';
    a.f = v;
    return a;
}

sh_script_earg sh_script_earg_vec(const float v[3])
{
    sh_script_earg a;
    memset(&a, 0, sizeof a);
    a.type = 'v';
    memcpy(a.v, v, sizeof a.v);
    return a;
}

sh_script_earg sh_script_earg_text(char type, const char *s)
{
    sh_script_earg a;
    memset(&a, 0, sizeof a);
    a.type = type == '1' ? '1' : 's';
    a.s = s ? s : "";
    return a;
}

sh_script_earg sh_script_earg_entity(void *ent)
{
    sh_script_earg a;
    memset(&a, 0, sizeof a);
    a.type = 'e';
    a.p = ent;
    return a;
}

sh_script_earg sh_script_earg_no_anim(void)
{
    sh_script_earg a;
    memset(&a, 0, sizeof a);
    a.type = '4';
    return a;
}

int sh_script_api_shared_actor(void *actor)
{
    if (!actor || sh_script_realm() == SH_API_REALM_CLIENT) return 0;
    return sh_script_remote_peers() == 0 || (ENG(spawn_id) && sh_script_networked(g_engine.spawn_id(actor)));
}

int sh_script_api_can_reference(void *child, void *master)
{
    uint32_t id;
    if (!child || !master || sh_script_realm() == SH_API_REALM_CLIENT) return 0;
    if (sh_script_remote_peers() == 0) return 1;
    if (!ENG(spawn_id)) return 0;
    id = g_engine.spawn_id(child);
    if (id == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    return !(id >> 24) || (sh_script_networked(id) && sh_script_networked(g_engine.spawn_id(master)));
}

/* Check retained entity arguments before both immediate and queued events.
 * A trace, a damage source or a point sampled from another entity is transient. */
static int event_refs_ok(void *ent, const char *name, const sh_script_earg *args, int n)
{
    if (!n) return 1;
    if (!args) return 0;
    if (_strnicmp(name, "bind", 4) && _stricmp(name, "setOwner") &&
        _stricmp(name, "setEnemy") && _stricmp(name, "setTarget")) return 1;
    for (int i = 0; i < n; ++i)
        if ((args[i].type == 'e' || args[i].type == 'E') && args[i].p &&
            !sh_script_api_can_reference(ent, args[i].p)) return 0;
    return 1;
}

int sh_script_api_event(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret)
{
    sh_script_earg r;
    int ok;
    memset(&r, 0, sizeof r);
    if (!ent || !name || n < 0 || n > SH_SCRIPT_EVENT_ARGS || !ENG(event) ||
        !event_refs_ok(ent, name, args, n)) {
        if (ret) *ret = r;
        return 0;
    }
    ok = g_engine.event(ent, name, args, n, &r, 0);
    if (ret) *ret = r;
    return ok;
}

int sh_script_api_post(void *ent, const char *name, const sh_script_earg *args, int n)
{
    if (!ent || !name || n < 0 || n > SH_SCRIPT_EVENT_ARGS || !ENG(event) ||
        !event_refs_ok(ent, name, args, n)) return 0;
    return g_engine.event(ent, name, args, n, NULL, 1);
}

static float earg_number(const sh_script_earg *r, int *ok)
{
    *ok = 1;
    if (r->type == 'f') return r->f;
    if (r->type == 'i') return (float)r->i;
    *ok = 0;
    return 0;
}

int sh_script_api_health(void *ent, float *cur, float *max)
{
    int kind = sh_script_api_kind(ent);
    if (kind == SH_SCRIPT_KIND_AI || kind == SH_SCRIPT_KIND_DEMON_PLAYER)
        return ENG(ai_health) && g_engine.ai_health(ent, cur, max);
    if (kind == SH_SCRIPT_KIND_PLAYER) {
        sh_script_earg r;
        int ok = 0, ok2 = 0;
        if (!sh_script_api_event(ent, "getPlayerHealth", NULL, 0, &r)) return 0;
        *cur = earg_number(&r, &ok);
        if (!ok || !sh_script_api_event(ent, "getPlayerMaxHealth", NULL, 0, &r)) return 0;
        *max = earg_number(&r, &ok2);
        return ok2;
    }
    return 0;
}

/* One row per entity with a standing request, made by the request and
 * dropped when its entity is gone (each frame) or when the handle table
 * releases it; the rows grow with the entities that have one. */
typedef struct anim_row {
    sh_script_handle handle;
    char *dest;              /* malloc'd node names */
    char *via;
    unsigned flags;
} anim_row;

static anim_row *g_anim;
static int g_nanim, g_canim;

static anim_row *anim_find(sh_script_handle h)
{
    int i;
    if (!h) return NULL;
    for (i = 0; i < g_nanim; i++) if (g_anim[i].handle == h) return &g_anim[i];
    return NULL;
}

static void anim_drop(int i)
{
    free(g_anim[i].dest);
    free(g_anim[i].via);
    g_anim[i] = g_anim[--g_nanim];
}

void sh_script_api_anim_reset(void)
{
    while (g_nanim) anim_drop(g_nanim - 1);
}

void sh_script_api_anim_request(sh_script_handle h, const char *dest, const char *via)
{
    anim_row *r = anim_find(h);
    char *d, *v;
    if (!h) return;
    d = _strdup(dest ? dest : "");
    v = _strdup(via ? via : "");
    if (!d || !v) { free(d); free(v); return; }
    if (!r) {
        if (g_nanim == g_canim) {
            int cap = g_canim ? g_canim * 2 : 64;
            anim_row *grown = (anim_row *)realloc(g_anim, (size_t)cap * sizeof *grown);
            if (!grown) { free(d); free(v); return; }
            g_anim = grown;
            g_canim = cap;
        }
        r = &g_anim[g_nanim++];
    } else {
        free(r->dest);
        free(r->via);
    }
    memset(r, 0, sizeof *r);
    r->handle = h;
    r->dest = d;
    r->via = v;
}

/* Node names compare without case; a request may name the state alone. */
static int node_is(const char *node, const char *want)
{
    const char *slash;
    if (!want[0] || !node[0]) return 0;
    if (!_stricmp(node, want)) return 1;
    if (strchr(want, '/')) return 0;
    slash = strrchr(node, '/');
    return slash && !_stricmp(slash + 1, want);
}

static void observe_row(anim_row *r, void *ent)
{
    char *node;   /* the node the engine reports, whole */
    if (!ent || !ENG(anim_node) || !(node = g_engine.anim_node(ent))) return;
    if (r->via[0]) {
        if (node_is(node, r->via)) r->flags |= SH_SCRIPT_ANIM_VIA_IN;
        else if (r->flags & SH_SCRIPT_ANIM_VIA_IN) r->flags |= SH_SCRIPT_ANIM_VIA_OUT;
    }
    if (node_is(node, r->dest)) {
        r->flags |= SH_SCRIPT_ANIM_DEST;
        if (r->via[0]) r->flags |= SH_SCRIPT_ANIM_VIA_OUT;   /* the web went through the via node */
    } else if (r->flags & SH_SCRIPT_ANIM_DEST) {
        r->flags |= SH_SCRIPT_ANIM_FINISHED;
    }
    free(node);
}

char *sh_script_api_anim_dest_of(sh_script_handle h)
{
    anim_row *r = anim_find(h);
    return r && r->dest[0] ? r->dest : NULL;
}

void sh_script_api_anim_observe(sh_script_handle h, void *ent)
{
    anim_row *r = anim_find(h);
    if (r) observe_row(r, ent);
}

unsigned sh_script_api_anim_flags(sh_script_handle h, void *ent, int *requested)
{
    anim_row *r = anim_find(h);
    if (requested) *requested = r != NULL;
    if (!r) return 0;
    observe_row(r, ent);
    return r->flags;
}

#define FRAME_FNS 8
static void (*g_frame_fns[FRAME_FNS])(void);

void sh_script_api_on_frame(void (*fn)(void))
{
    int i;
    for (i = 0; i < FRAME_FNS; i++) {
        if (g_frame_fns[i] == fn) return;
        if (!g_frame_fns[i]) { g_frame_fns[i] = fn; return; }
    }
}

static void frame_fns(void)
{
    int i;
    for (i = 0; i < FRAME_FNS; i++) if (g_frame_fns[i]) g_frame_fns[i]();
}

static int g_room = -1;   /* free engine entity slots this frame, -1 unread */

static void read_room(void)
{
    int n, num, used = 0;
    g_room = -1;
    if (!ENG(slots) || !ENG(slot_spawn_id)) return;
    n = g_engine.slots();
    for (num = 0; num < n; num++) if (g_engine.slot_spawn_id(num) != SH_SCRIPT_SPAWN_ID_NONE) used++;
    g_room = used < SH_SCRIPT_ENGINE_ENTITIES ? SH_SCRIPT_ENGINE_ENTITIES - used : 0;
}

void sh_script_api_check_room(lua_State *L, const char *call)
{
    if (g_room < 0) read_room();
    if (g_room >= 0 && g_room <= SH_SCRIPT_ENGINE_RESERVE)
        sh_script_refuse(L, "\"%s\" cannot add an entity now: the game holds at most %d entities at once and nearly "
                            "all are in use; remove some first", call, SH_SCRIPT_ENGINE_ENTITIES);
    if (g_room > 0) g_room--;
}

static sh_script_sdk_runtime g_sdk_runtime;

void sh_script_set_sdk_runtime(const sh_script_sdk_runtime *rt)
{
    if (rt) g_sdk_runtime = *rt;
    else memset(&g_sdk_runtime, 0, sizeof g_sdk_runtime);
}

const sh_script_sdk_runtime *sh_script_sdk_runtime_get(void) { return &g_sdk_runtime; }

int sh_script_api_has_room(void)
{
    if (g_room < 0) read_room();
    if (g_room >= 0 && g_room <= SH_SCRIPT_ENGINE_RESERVE) return 0;
    if (g_room > 0) g_room--;
    return 1;
}

void sh_script_api_frame(void)
{
    int i;
    g_room = -1;   /* Count free slots on the first spawn request this frame. */
    for (i = 0; i < g_nanim; i++) {
        anim_row *r = &g_anim[i];
        void *ent;
        if (!sh_script_handle_known(r->handle)) {   /* removed, or a handle of a previous map */
            anim_drop(i--);
            continue;
        }
        if (r->flags & SH_SCRIPT_ANIM_FINISHED) continue;
        ent = resolve_handle(r->handle);
        if (ent) observe_row(r, ent);
    }
    frame_fns();
}

#ifdef SH_SCRIPT_PURE

int sh_script_api_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    (void)results; (void)count; (void)module_base;
    sh_script_api_register();
    return 1;
}

void *sh_script_decl_manager(void) { return NULL; }
void *sh_script_decl_type_manager(const char *type) { (void)type; return NULL; }
void *sh_script_decl_find(const char *type, const char *name)
{
    return ENG(decl) ? g_engine.decl(type, name) : NULL;
}

#else /* the engine side */

#include "script_api_reflect.h"
#include "api/ai/script_api_ai.h"
#include "api/physics/physics.h"
#include "api/player/script_api_player.h"
#include "../backend_log.h"
#include "../entity.h"
#include "../engine_build.h"
#include "../typeinfo.h"
#include "../modscene_decl.h"
#include "../engine_globals.h"
#include "../commands.h"
#include "api/ui/script_hud_text.h"
#include "../host_image.h"
#include "../strids.h"
#include "../modserve.h"
#include "../modbundle.h"
#include "script_source.h"
#include "script_hook_sites.h"

/* Resolve a request only in this Play's selected build. An index refresh or
 * an edit under a local build must not supply bytes from another package. */
static int package_read(const char *salt, const char *hash, const char *path, char **out, size_t *len)
{
    sh_modserve_hit hit;
    unsigned char *bytes = NULL;
    char *request, actual[SH_MB_HASH_HEX + 1];
    int result = 0;
    *out = NULL;
    *len = 0;
    request = sh_textf("mods/%s/%s", salt, path);
    if (!request) return -1;
    sh_modserve_read_begin();
    if (sh_modserve_lookup(request, &hit) && !hit.is_stock && !hit.is_shadow &&
        hit.request && !_stricmp(hit.request, request) && hit.bundle_id && !_stricmp(hit.bundle_id, salt) &&
        hit.bundle_hash && !_stricmp(hit.bundle_hash, hash) && hit.file_hash) {
        result = -1;
        if (sh_modserve_open(request, &bytes, len) == 1 && *len == hit.size) {
            sh_mb_sha256_hex(bytes, *len, actual);
            if (!_stricmp(actual, hit.file_hash) && (*out = (char *)malloc(*len + 1)) != NULL) {
                memcpy(*out, bytes, *len);
                (*out)[*len] = 0;
                result = 1;
            }
        }
    }
    sh_modserve_read_end();
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    free(request);
    return result;
}


/* The first API_SIG_COUNT are required; the rest are optional. */
enum { API_SIG_PROCESS, API_SIG_POST, API_SIG_CLEAR, API_SIG_ENTITY, API_SIG_TRACE, API_SIG_COUNT,
       API_SIG_DIFFICULTY = API_SIG_COUNT, API_SIG_TAG_FIND, API_SIG_TAG_WORLD, API_SIG_AF_DELETE,
       API_SIG_FACTION_NAME, API_SIG_CLIP_TOUCHING, API_SIG_TIME_RESET, API_SIG_TIME_SET_SCALE,
       API_SIG_TIME_GET_SCALE, API_SIG_TIME_START_SLOWMO, API_SIG_TIME_EXIT_SLOWMO, API_SIG_ALL };
/* Their signatures (src/sdk/sigs/core.json), in the order above. */
static const sh_sig_id API_SIG_ID[API_SIG_ALL] = {
    SH_SIG_ScriptProcessEventArgs, SH_SIG_ScriptPostEventArgs, SH_SIG_ScriptEventArgClear, SH_SIG_ScriptEventArgEntity,
    SH_SIG_ScriptTraceQuery, SH_SIG_ScriptDifficulty, SH_SIG_TagInfoLookup, SH_SIG_ScriptTagWorld,
    SH_SIG_ScriptAfDeleteConstraint, SH_SIG_ScriptSetFactionName, SH_SIG_ScriptClipTouchingBounds,
    SH_SIG_ScriptTimeReset, SH_SIG_ScriptTimeSetScale, SH_SIG_ScriptTimeGetScale, SH_SIG_ScriptTimeStartSlowMotion,
    SH_SIG_ScriptTimeExitSlowMotion
};

/* idGameLocal */
#define GAME_TIME_MGR_SLOT  0x1F0u      /* idGameLocal::GetTimeManager() -> game + 0x49D210 */
#define GAME_TIME_SLOT      0x220u
#define GAME_DIFFICULTY_SLOT 0x670u
#define GAME_CREATE_SLOT    0x448u
#define GAME_FINISH_SLOT    0x458u
#define GAME_LOOKUP_SLOT    0x7F0u      /* +0x7F8: the same, then the idEntity cast */
#define GAME_TRACES         0xE0878u
#define GAME_TIME_MGR_OFF   0x49D210u
/* idGameTimeManagerLocal vtable slots (VK 0x142014CF8 / GL 0x14202EAC8) */
#define TIME_MGR_RESET_SLOT       0x008u
#define TIME_MGR_SET_SCALE_SLOT   0x050u
#define TIME_MGR_GET_SCALE_SLOT   0x130u
#define TIME_MGR_START_SLOW_SLOT  0x178u
#define TIME_MGR_EXIT_SLOW_SLOT   0x180u
#define TIME_GROUP_GAME           1
#define TIME_GROUP_SYNC           2
/* idEntity */
#define ENT_NUMBER          0x08u
#define ENT_DECL            0x6D0u
#define ENT_PHYSICS         0x808u
#define ENT_SPAWN_POSE      0x3A8u      /* spawnPosition, spawnOrientation rows at +0x3B4 */
#define VSLOT_SET_ORIGIN    0x338u
#define VSLOT_SET_AXIS      0x358u
#define VSLOT_ACTIVATE_PHYSICS 0x3C0u  /* idEntity slot 120: VK 0x140817bf0 / GL 0x140816d20 */
#define PSLOT_GET_ORIGIN    0x80u
#define PSLOT_GET_AXIS      0x88u
#define PSLOT_ABS_BOUNDS    0x58u
#define DECL_NAME           0x08u
#define DECL_STATE          0x2Cu       /* bit 0 failed to load, bit 1 not loaded */
/* idAI2 */
#define AI_HEALTH           0x2B290u
#define HEALTH_MAX          0x14u
#define HEALTH_CUR          0x1Cu
#define HEALTH_HEAL_SLOT    0x58u
#define AI_ANIMWEB          0x225C8u
#define AI_ANIM_NODE        0x2271Cu
#define WEB_NODES           0x58u
#define WEB_SUBWEBS         0x70u
#define WEB_SUBWEB_COUNT    0x78u
#define WEB_SUBWEB_STRIDE   0x38u
#define WEB_SUBWEB_NAME     0x18u
#define WEB_STATES          0x88u
#define WEB_STATE_COUNT     0x90u
/* events */
#define EVMGR_VSLOT         0x90u
#define EV_FIND_VSLOT       0x10u
#define EV_FORMAT           0x08u
#define EV_NUMARGS          0x2Cu
#define EV_FLAGS            0x38u       /* idEventDef.flags */
/* traces */
#define TRACE_CONTENTS      0x103085u   /* the SnapMap laser hazard's mask: the world, players and demons */
#define TRACE_BLOCKS_DEMONS 0x20010u    /* what a Blocking Box adds to its contents when Block Demons is ticked */
#define TRACE_RESULT_SIZE   0x80u
#define TRACE_END           0x04u
#define TRACE_NORMAL        0x44u
#define TRACE_HIT_ID        0x6Cu
#define CLIP_MODEL_ABS_BOUNDS 0x18u     /* idClipModel::absBounds (idBounds: mins[3], maxs[3]) */
#define CLIP_MODEL_SPAWN_ID   0x48u     /* idClipModel::spawnId (uint32_t, resolved via game vtable +0x7F8) */
#define CLIP_TOUCHING_CAP     1024
#define ENTITY_SLOTS        0x3FFE

typedef struct { char type; char pad[7]; uint64_t value; uint64_t extra; } eng_arg;
typedef void *(*process_fn)(void *obj, void *ret, void *def, int n, eng_arg *a0, eng_arg *a1, eng_arg *a2,
                            eng_arg *a3, eng_arg *a4, eng_arg *a5, eng_arg *a6, eng_arg *a7);
typedef char  (*post_fn)(void *obj, void *def, int ms, int n, ...);
typedef void  (*clear_fn)(void *arg);
typedef void *(*arg_entity_fn)(void *arg, void *ent);
typedef void *(*trace_fn)(void *traces, uint64_t *handle, void *result, const float *start, const float *end,
                          void *clip, const float *axis, uint32_t contents, uint32_t pass, unsigned char keep,
                          const char *name, uint32_t pass2);
typedef int   (*clip_touching_fn)(void *clip, const float bounds[6], uint32_t content_mask,
                                  void **clip_models, int max_count);
typedef struct {
    float ease_in_sec;
    float duration_sec;
    float ease_out_sec;
    float time_scale;
    void *time_scale_table;
} sh_slowmo_parms;
typedef void  (*time_reset_fn)(void *mgr);
typedef void  (*time_set_scale_fn)(void *mgr, float scale, int time_group);
typedef float (*time_get_scale_fn)(void *mgr, int time_group);
typedef void  (*time_start_slowmo_fn)(void *mgr, const sh_slowmo_parms *parms);
typedef void  (*time_exit_slowmo_fn)(void *mgr);
typedef void *(*lookup_fn)(void *gm, const uint32_t *spawn_id);
typedef int   (*time_fn)(void *gm, int group);
typedef int   (*difficulty_fn)(void *gm);
typedef const float *(*phys_get_fn)(void *phys, int id);
typedef void  (*set_vec_fn)(void *ent, const float *v);
typedef void  (*vfn0_fn)(void *ent);
typedef unsigned char (*heal_fn)(void *health, int component, float amount, unsigned char overflow,
                                 unsigned char allow_over_max);
typedef void *(*vfn_name_fn)(void *self, const char *name);
typedef void *(*vfn0r_fn)(void *self);
typedef void *(*create_fn)(void *gm, void *decl, void *edit_args);
typedef void  (*finish_fn)(void *gm, void *ent, int entnum, unsigned long long spawn_id, int arg5, void *arg6);
typedef void *(*type_fn)(void *registry, const char *type);
typedef void *(*find_decl_fn)(void *manager, const char *name, unsigned char make_default);

static const uint8_t *g_base;
static process_fn    g_process;
static post_fn       g_post;
static clear_fn      g_clear;
static arg_entity_fn g_arg_entity;
static trace_fn      g_trace;
static clip_touching_fn g_clip_touching;
static void         *g_lookup;          /* idGameLocal vtable +0x7F0, checked against the live vtable */
static int           g_lookup_checked;  /* 1 verified, -1 refused */
static create_fn     g_create;
static finish_fn     g_finish;
static const uint8_t *g_decl_anchor;
static void         *g_decl_register;
static type_fn       g_decl_type;
static find_decl_fn  g_decl_find;
static difficulty_fn g_difficulty;
static time_reset_fn        g_time_reset;
static time_set_scale_fn    g_time_set_scale;
static time_get_scale_fn    g_time_get_scale;
static time_start_slowmo_fn g_time_start_slowmo;
static time_exit_slowmo_fn  g_time_exit_slowmo;
static uintptr_t     g_vt_ai, g_vt_player, g_vt_health;
static char *g_log_last;   /* the last line logged, malloc'd */
static const float   k_identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };

static void api_log(const char *fmt, ...)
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

/* Only access violations are contained; an engine idException must reach
 * the engine's own handler. */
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

static void *vfn(void *obj, size_t slot)
{
    void *vt = read_ptr(obj, 0);
    return vt ? read_ptr(vt, slot) : NULL;
}

/* The engine's NUL-terminated text at src, whole (malloc'd; free); NULL when
 * unreadable or out of memory. */
static char *read_cstr_dup(const char *src)
{
    size_t n = 0;
    char *out;
    if (!src) return NULL;
    __try { while (src[n]) n++; } __except (av_only(GetExceptionCode())) { return NULL; }
    out = (char *)malloc(n + 1);
    if (!out) return NULL;
    __try { memcpy(out, src, n); } __except (av_only(GetExceptionCode())) { free(out); return NULL; }
    out[n] = 0;
    return out;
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

static int lookup_ok(void *gm)
{
    if (g_lookup_checked) return g_lookup_checked == 1;
    g_lookup_checked = g_lookup && vfn(gm, GAME_LOOKUP_SLOT) == g_lookup ? 1 : -1;
    if (g_lookup_checked != 1)
        api_log("Mod scripts: the game's entity lookup is not where this version of Snapmap+ expects it, so script "
                "calls on entities answer nothing.");
    return g_lookup_checked == 1;
}

static void *e_resolve(uint32_t spawn_id)
{
    void *gm = sh_entity_gamemgr();
    lookup_fn f;
    void *ent = NULL;
    if (!gm || !lookup_ok(gm)) return NULL;
    f = (lookup_fn)vfn(gm, GAME_LOOKUP_SLOT + 8);
    if (!f) return NULL;
    __try { ent = f(gm, &spawn_id); } __except (av_only(GetExceptionCode())) { ent = NULL; }
    return ent;
}

static uint32_t e_slot_spawn_id(int number)
{
    void *gm = sh_entity_gamemgr();
    uint32_t id = SH_SCRIPT_SPAWN_ID_NONE;
    if (!gm || number < 0 || number >= ENTITY_SLOTS) return id;
    __try { id = *(const uint32_t *)((const uint8_t *)gm + SH_SCRIPT_GAME_SPAWN_IDS + (size_t)number * 4); }
    __except (av_only(GetExceptionCode())) { id = SH_SCRIPT_SPAWN_ID_NONE; }
    return id;
}

static uint32_t e_spawn_id(void *ent)
{
    int num = -1;
    if (!ent) return SH_SCRIPT_SPAWN_ID_NONE;
    __try { num = *(const int *)((const uint8_t *)ent + ENT_NUMBER); }
    __except (av_only(GetExceptionCode())) { num = -1; }
    return e_slot_spawn_id(num);
}

static int e_slots(void)
{
    return ENTITY_SLOTS;
}

static int e_spawn_ids(uint32_t *out, int count)
{
    const uint8_t *gm = (const uint8_t *)sh_entity_gamemgr();
    if (!gm || count != ENTITY_SLOTS) return 0;
    __try { memcpy(out, gm + SH_SCRIPT_GAME_SPAWN_IDS, (size_t)count * sizeof *out); }
    __except (av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static void (*g_set_faction_name)(void *actor, const void *const *name);

static int e_set_faction_name(void *actor, const void *name)
{
    if (!actor || !name || !g_set_faction_name) return 0;
    __try { g_set_faction_name(actor, &name); }
    __except (av_only(GetExceptionCode())) { return 0; }
    return 1;
}

static int e_affiliation(void *ai, sh_script_affiliation *out)
{
    const sh_rf_host *host = sh_script_reflect_host();
    sh_rf_field team, faction, decl, name;
    const uint8_t *actor = (const uint8_t *)ai;
    if (!ai || !host || !host->read ||
        !sh_rf_find_field(host, "idAI2", "team", &team) || strcmp(team.type, "gameTeam_t") || team.size != sizeof out->team ||
        !sh_rf_find_field(host, "idActor", "faction", &faction) || strcmp(faction.type, "idFaction") ||
        !sh_rf_find_field(host, "idFaction", "myFaction", &decl) || strcmp(decl.type, "idDeclFaction") ||
        !decl.ops || strcmp(decl.ops, "*") || decl.size != sizeof out->faction_decl ||
        !sh_rf_find_field(host, "idActor", "factionName", &name) || strcmp(name.type, "idAtomicString") ||
        name.size != sizeof out->graph_name) return 0;
    return host->read(host->ctx, actor + team.offset, &out->team, sizeof out->team) &&
           host->read(host->ctx, actor + faction.offset + decl.offset, &out->faction_decl, sizeof out->faction_decl) &&
           host->read(host->ctx, actor + name.offset, &out->graph_name, sizeof out->graph_name) && out->graph_name != NULL;
}

static int e_kind(void *ent)
{
    uintptr_t vt = (uintptr_t)read_ptr(ent, 0);
    if (!vt) return SH_SCRIPT_KIND_GONE;
    if (g_vt_ai && vt == g_vt_ai) return SH_SCRIPT_KIND_AI;
    if (g_vt_player && vt == g_vt_player) return SH_SCRIPT_KIND_PLAYER;
    if (g_vt_demon_custom && vt == g_vt_demon_custom) return SH_SCRIPT_KIND_DEMON_PLAYER;
    {
        const char *cls = sh_rtti_class_of((const void *const *)vt);
        if (!cls) cls = sh_script_reflect_class_of(ent);
        if (cls && (!strcmp(cls, "idDemonPlayer") || !strncmp(cls, "idDemonPlayer_", 14)))
            return SH_SCRIPT_KIND_DEMON_PLAYER;
    }
    return SH_SCRIPT_KIND_OTHER;
}

static int phys_read(void *ent, size_t slot, int body, float *out, size_t n)
{
    void *phys = read_ptr(ent, ENT_PHYSICS);
    phys_get_fn get = (phys_get_fn)vfn(phys, slot);
    int ok = 0;
    if (!get) return 0;
    __try {
        const float *v = get(phys, body);
        if (v) { memcpy(out, v, n * sizeof(float)); ok = 1; }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_origin(void *ent, float out[3])
{
    return phys_read(ent, PSLOT_GET_ORIGIN, 0, out, 3);
}

static int e_axis(void *ent, float out[9])
{
    return phys_read(ent, PSLOT_GET_AXIS, 0, out, 9);
}

static int e_bounds_center(void *ent, float out[3])
{
    float bounds[6];
    if (!phys_read(ent, PSLOT_ABS_BOUNDS, -1, bounds, 6)) return 0;
    for (int i = 0; i < 3; i++) out[i] = (bounds[i] + bounds[i + 3]) * 0.5f;
    return 1;
}

static int e_body_axis(void *ent, float out[9])
{
    /* idAI2::SetAxis writes aiVolatile.physics.bodyOrientation.currentAxis on both renderers. */
    const float *axis;
    if (e_kind(ent) != SH_SCRIPT_KIND_AI) return e_axis(ent, out);
    __try {
        axis = *(const float **)((uint8_t *)ent + 0xDF20);
        if (!axis) return 0;
        memcpy(out, axis, 9 * sizeof *out);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

/* The pair the engine's setOrigin event makes: the entity's SetOrigin /
 * SetAxis, then ActivatePhysics. */
static int e_place(void *ent, const float *origin, const float *axis)
{
    set_vec_fn set_origin = (set_vec_fn)vfn(ent, VSLOT_SET_ORIGIN);
    set_vec_fn set_axis = (set_vec_fn)vfn(ent, VSLOT_SET_AXIS);
    vfn0_fn activate = (vfn0_fn)vfn(ent, VSLOT_ACTIVATE_PHYSICS);
    int ok = 0;
    if (!set_origin || !set_axis || !activate) return 0;
    __try {
        if (origin) set_origin(ent, origin);
        if (axis) set_axis(ent, axis);
        activate(ent);
        ok = 1;
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* md6Def tags: the demon's animator (+0x3DB0), its model decl (+0xE90) and
 * that decl's prop list (+0x210), whose "_info" prop holds the tags; the
 * row's +0x1C short is a global joint-pool handle (-1: no such tag) that
 * idMD6Skel::GetJointHandle maps to the skeleton's local joint index via
 * model(+0x60)->skel(+0x138)->data(+0x40). Both renderers. */
#define ENT_ANIMATOR    0x3DB0u
#define ANIMATOR_MODEL  0xE90u
#define MODEL_PROPS     0x210u
#define TAG_ROW_JOINT   0x1Cu
typedef const uint8_t *(*tag_find_fn)(const void *props, const char *prop, const char *tag);
typedef uint64_t (*tag_world_fn)(void *animator, int mode, const void *row, float *pos, float *axis);
static tag_find_fn  g_tag_find;
static tag_world_fn g_tag_world;

static int e_tag_pose(void *ent, const char *name, float pos[3], float axis[9], int *parent_joint)
{
    float p[3], m[9];
    int ok = -1, k;
    if (!g_tag_find || !g_tag_world || !ent || !name) return -1;
    k = e_kind(ent);
    if (k != SH_SCRIPT_KIND_AI && k != SH_SCRIPT_KIND_DEMON_PLAYER) return 0;
    __try {
        uint8_t *animator = *(uint8_t * const *)((const uint8_t *)ent + ENT_ANIMATOR);
        const uint8_t *model = animator ? *(const uint8_t * const *)(animator + ANIMATOR_MODEL) : NULL;
        const uint8_t *row = model ? g_tag_find(model + MODEL_PROPS, "_info", name) : NULL;
        if (!row || *(const int16_t *)(row + TAG_ROW_JOINT) == -1) ok = 0;
        else {
            ok = (g_tag_world(animator, 1, row, p, m) & 0xFF) ? 1 : -1;
            if (ok == 1 && parent_joint) {
                const uint8_t *md6 = read_ptr(model, 0x60);
                const uint8_t *skel_decl = read_ptr(md6, 0x138);
                const uint8_t *skeleton = read_ptr(skel_decl, 0x40);
                int idx = sh_script_skel_joint_index(skeleton, *(const int16_t *)(row + TAG_ROW_JOINT));
                if (idx < 0) ok = -1;
                else *parent_joint = idx;
            }
        }
    } __except (av_only(GetExceptionCode())) { ok = -1; }
    if (ok == 1) {
        memcpy(pos, p, sizeof p);
        if (axis) memcpy(axis, m, sizeof m);
    }
    return ok;
}

static int e_tag(void *ent, const char *name, float pos[3], float axis[9])
{
    return e_tag_pose(ent, name, pos, axis, NULL);
}

static int e_joint_snapshot(void *ent, const int *joints, size_t count, float *out, int *ticks)
{
    const char *cls = sh_script_reflect_class_of(ent);
    const size_t final_offset = SH_RVA(0x430, 0x2f0);
    const size_t outputs_offset = SH_RVA(0x450, 0x310);
    if (!final_offset || !outputs_offset || !cls || !sh_script_reflect_is_a(cls, "idAnimatedEntity")) return 0;
    __try {
        const uint8_t *tree = read_ptr(ent, ENT_ANIMATOR);
        const uint8_t *anim = read_ptr(tree, ANIMATOR_MODEL + sizeof(void *));
        const uint8_t *model = read_ptr(read_ptr(anim, 0), 0x60);
        const uint8_t *skeleton = read_ptr(read_ptr(model, 0x138), 0x40);
        const float *final = read_ptr(anim, final_offset);
        const uint8_t *published = read_ptr(anim, outputs_offset);
        if (!final || !skeleton || !published || !published[0xb54] || !count || count > 256) return 0;
        const int frame = *(const int *)(published + 0xb58);
        const unsigned joint_count = *(const uint16_t *)(skeleton + 2);
        if (frame < 0 || !joint_count || joint_count > 256) return 0;
        /* FinishFrame swaps finalPose and blendOutputs together on the game thread. */
        for (size_t i = 0; i < count; i++) {
            if ((unsigned)joints[i] >= joint_count) return 0;
            memcpy(out + i * 12, final + (size_t)joints[i] * 12, 12 * sizeof(float));
            for (int k = 0; k < 12; k++) if (!isfinite(out[i * 12 + k])) return 0;
        }
        if (read_ptr(anim, final_offset) != final || read_ptr(anim, outputs_offset) != published ||
            *(const int *)(published + 0xb58) != frame) return 0;
        *ticks = frame;
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int web_holds_animation(void *context, const uint8_t *clip, const char *name)
{
    const uint8_t *web = context;
    if (!web) return 0;
    const uint8_t *states = read_ptr(web, 0x348);
    int roles = *(const int *)(web + 0x350);
    for (int role = 0; states && role < roles; role++) {
        const uint8_t *state = states + (size_t)role * 128;
        const uint8_t *const *trees = read_ptr(state, 0x18);
        int cached = *(const int *)(state + 0x20);
        if (cached < 0 || cached > 8) return 0;
        for (int j = 0; trees && j < cached; j++) {
            const uint8_t *tree = trees[j];
            if (!tree || read_ptr(tree, 0x10) != web) continue;
            const uint8_t *const *leaves = read_ptr(tree, 0x30);
            int n = *(const int *)(tree + 0x38);
            for (int i = 0; leaves && i < n; i++) {
                const uint8_t *anim = read_ptr(leaves[i], 0x10);
                if (anim && read_ptr(anim, 0x58) == clip && (!name || read_ptr(anim, 8) == name)) return 1;
            }
        }
    }
    return 0;
}

static size_t e_animation_sample(void *ent, sh_animation_sample *out, size_t capacity)
{
    const char *cls = sh_script_reflect_class_of(ent);
    const size_t command_offset = SH_RVA(0x408, 0x2c8);
    if (!command_offset || !cls || !sh_script_reflect_is_a(cls, "idAnimatedEntity")) return 0;
    __try {
        const uint8_t *tree = read_ptr(ent, ENT_ANIMATOR);
        const uint8_t *anim = read_ptr(tree, ANIMATOR_MODEL + sizeof(void *));
        void *master = ent;
        if (e_kind(ent) != SH_SCRIPT_KIND_AI) master = e_resolve(*(const uint32_t *)((const uint8_t *)ent + 0x3d10));
        void *web = e_kind(master) == SH_SCRIPT_KIND_AI ? (uint8_t *)master + 0x222b8 : NULL;
        return anim ? sh_animation_from_animator(anim + command_offset, out, capacity, web_holds_animation, web) : 0;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static void *e_pose_bind(void *const *entities, size_t nroles)
{
    sh_pose_role_keys keys[16];
    const size_t command_offset = SH_RVA(0x408, 0x2c8);
    const size_t job_offset = SH_RVA(0x420, 0x2e0);
    size_t i;
    if (!sh_pose_driver_ready() || !entities || !nroles || nroles > 16 || !command_offset || !job_offset) return NULL;
    for (i = 0; i < nroles; i++) {
        const char *cls = sh_script_reflect_class_of(entities[i]);
        void *commands = NULL, *job = NULL;
        if (!cls || !sh_script_reflect_is_a(cls, "idAnimatedEntity")) return NULL;
        __try {
            const uint8_t *tree = read_ptr(entities[i], ENT_ANIMATOR);
            const uint8_t *anim = read_ptr(tree, ANIMATOR_MODEL + sizeof(void *));
            if (anim) {
                commands = read_ptr(anim, command_offset);
                job = read_ptr(anim, job_offset);
            }
        } __except (av_only(GetExceptionCode())) {
            return NULL;
        }
        if (!commands || !job) return NULL;
        keys[i].job = job;
        keys[i].commands = commands;
    }
    return sh_pose_driver_bind(keys, nroles);
}

static int e_pose_publish(void *group, size_t role_idx, const struct sh_pose_driver *drivers, size_t count)
{
    return sh_pose_driver_publish((sh_pose_group *)group, role_idx, drivers, count);
}

static void e_pose_unbind(void *group)
{
    sh_pose_driver_unbind((sh_pose_group *)group);
}

static void *e_entity_def(void *ent) { return read_ptr(ent, ENT_DECL); }

static int e_def_name(void *ent, char *out, size_t cap)
{
    void *decl = e_entity_def(ent);
    return decl && read_cstr((const char *)read_ptr(decl, DECL_NAME), out, cap) && out[0];
}

static void *evmgr(void)
{
    void *declmgr = sh_typeinfo_get_declmgr();
    vfn0r_fn acc = (vfn0r_fn)vfn(declmgr, EVMGR_VSLOT);
    void *m = NULL;
    if (!acc) return NULL;
    __try { m = acc(declmgr); } __except (av_only(GetExceptionCode())) { m = NULL; }
    return m;
}

/* The event definition named `name` with exactly n arguments whose types the
 * caller's match (a 'b' takes an 'i'). */
static void *find_event(const char *name, const sh_script_earg *args, int n)
{
    void *m = evmgr(), *def = NULL;
    vfn_name_fn find = (vfn_name_fn)vfn(m, EV_FIND_VSLOT);
    char format[16];
    int numargs = -1, i;
    if (!find) return NULL;
    __try { def = find(m, name); } __except (av_only(GetExceptionCode())) { def = NULL; }
    if (!def) return NULL;
    if (!read_cstr((const char *)read_ptr(def, EV_FORMAT), format, sizeof format)) return NULL;
    __try { numargs = *(const int *)((const uint8_t *)def + EV_NUMARGS); }
    __except (av_only(GetExceptionCode())) { numargs = -1; }
    if (numargs != n || (int)strlen(format) != n) {
        api_log("Mod scripts: the game's event %s does not take the arguments Snapmap+ sends (%d, format '%s').",
                name, numargs, format);
        return NULL;
    }
    for (i = 0; i < n; i++) {
        char want = format[i], have = args[i].type;
        if (want == have || (want == 'b' && have == 'i') || (want == 'e' && have == 'E')) continue;
        api_log("Mod scripts: the game's event %s takes '%c' as argument %d, not '%c'.", name, want, i + 1, have);
        return NULL;
    }
    return def;
}

static int e_event_format(const char *name, char *format, size_t cap)
{
    void *m = evmgr(), *def = NULL;
    vfn_name_fn find = (vfn_name_fn)vfn(m, EV_FIND_VSLOT);
    if (!find || !name || !format || !cap) return 0;
    __try { def = find(m, name); } __except (av_only(GetExceptionCode())) { def = NULL; }
    if (!def) return 0;
    format[0] = 0;
    if (read_ptr(def, EV_FORMAT) && !read_cstr((const char *)read_ptr(def, EV_FORMAT), format, cap)) return 0;
    return 1;
}

static int e_event_flags(const char *name, int set)
{
    void *m = evmgr(), *def = NULL;
    vfn_name_fn find = (vfn_name_fn)vfn(m, EV_FIND_VSLOT);
    int flags = -1;
    if (!find || !name) return -1;
    __try {
        def = find(m, name);
        if (def) {
            int *p = (int *)((uint8_t *)def + EV_FLAGS);
            if (set & ~*p) *p |= set;
            flags = *p;
        }
    } __except (av_only(GetExceptionCode())) { flags = -1; }
    return flags;
}

/* Build engine arguments; 0 when an entity argument could not be built. */
static int build_args(const sh_script_earg *args, int n, eng_arg *a)
{
    int i;
    memset(a, 0, sizeof(eng_arg) * SH_SCRIPT_EVENT_ARGS);
    for (i = 0; i < n; i++) {
        switch (args[i].type) {
        case 'i': a[i].type = 'i'; a[i].value = (uint64_t)(uint32_t)args[i].i; break;
        case 'f': { uint32_t bits; memcpy(&bits, &args[i].f, 4); a[i].type = 'f'; a[i].value = bits; break; }
        case 'v': case 'a': a[i].type = args[i].type; memcpy(&a[i].value, args[i].v, 3 * sizeof(float)); break;
        case 's': case '1': case '2': a[i].type = args[i].type; a[i].value = (uint64_t)(uintptr_t)args[i].s; break;
        case 'd': case 'r': a[i].type = args[i].type; a[i].value = (uint64_t)(uintptr_t)args[i].p; break;
        case 'c':
            a[i].type = 'c';
            memcpy(&a[i].value, args[i].v, 3 * sizeof(float));
            memcpy((uint8_t *)&a[i].value + 3 * sizeof(float), &args[i].w, sizeof(float));
            break;
        case '4': a[i].type = '4'; a[i].value = 0; break;
        case 'E':                                 /* an entity, or none */
            if (!args[i].p) { a[i].type = 'e'; a[i].value = SH_SCRIPT_SPAWN_ID_NONE; break; }
            {
                int ok = 0;
                __try { g_arg_entity(&a[i], args[i].p); ok = 1; } __except (av_only(GetExceptionCode())) { ok = 0; }
                if (!ok) return 0;
            }
            break;
        case 'e': {
            int ok = 0;
            if (!args[i].p) return 0;
            __try { g_arg_entity(&a[i], args[i].p); ok = 1; } __except (av_only(GetExceptionCode())) { ok = 0; }
            if (!ok) return 0;
            break;
        }
        default: return 0;
        }
    }
    return 1;
}

static int e_event(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int post)
{
    eng_arg a[SH_SCRIPT_EVENT_ARGS];
    uint8_t r[0x18];
    void *def;
    int ok = 0;
    if (!g_process || !g_post || !g_clear || !g_arg_entity) return 0;
    def = find_event(name, args, n);
    if (!def || !build_args(args, n, a)) return 0;
    if (post) {
        __try {
            switch (n) {   /* PostEventArgs reads its arguments as varargs */
            case 0: ok = g_post(ent, def, 0, 0) != 0; break;
            case 1: ok = g_post(ent, def, 0, 1, &a[0]) != 0; break;
            case 2: ok = g_post(ent, def, 0, 2, &a[0], &a[1]) != 0; break;
            case 3: ok = g_post(ent, def, 0, 3, &a[0], &a[1], &a[2]) != 0; break;
            case 4: ok = g_post(ent, def, 0, 4, &a[0], &a[1], &a[2], &a[3]) != 0; break;
            case 5: ok = g_post(ent, def, 0, 5, &a[0], &a[1], &a[2], &a[3], &a[4]) != 0; break;
            case 6: ok = g_post(ent, def, 0, 6, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) != 0; break;
            case 7: ok = g_post(ent, def, 0, 7, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6]) != 0; break;
            default: ok = g_post(ent, def, 0, 8, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7]) != 0; break;
            }
        } __except (av_only(GetExceptionCode())) { ok = 0; }
    } else {
        memset(r, 0, sizeof r);
        __try {
            g_process(ent, r, def, n, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7]);
            ok = 1;
        } __except (av_only(GetExceptionCode())) { ok = 0; }
        if (ret) {
            memset(ret, 0, sizeof *ret);
            if (ok) {
                ret->type = (char)r[0];
                memcpy(&ret->i, r + 8, 4);
                memcpy(&ret->f, r + 8, 4);
                memcpy(ret->v, r + 8, 3 * sizeof(float));
                memcpy(&ret->p, r + 8, sizeof ret->p);   /* a 'd' decl; an 'e' return is not a pointer */
                if (ret->type == 's' || ret->type == '1' || ret->type == '2') ret->s = (const char *)ret->p;
            }
        }
        __try { g_clear(r); } __except (av_only(GetExceptionCode())) { }
    }
    return ok;
}

#define DEMON_HEALTH_EMBED 0x29988u
#define DEMON_HEALTH_PTR   0x29A30u

static uint8_t *demon_health_object(void *demon)
{
    uint8_t *h;
    if (!demon || e_kind(demon) != SH_SCRIPT_KIND_DEMON_PLAYER) return NULL;
    h = (uint8_t *)read_ptr(demon, DEMON_HEALTH_PTR);
    if (!h) h = (uint8_t *)demon + DEMON_HEALTH_EMBED;
    return read_ptr(h, 0) ? h : NULL;
}

static void *ai_health_object(void *ai)
{
    uint8_t *h = (uint8_t *)ai + AI_HEALTH;
    return g_vt_health && (uintptr_t)read_ptr(h, 0) == g_vt_health ? h : NULL;
}

static int e_ai_health(void *ai, float *cur, float *max)
{
    uint8_t *h = (e_kind(ai) == SH_SCRIPT_KIND_DEMON_PLAYER)
               ? demon_health_object(ai) : (uint8_t *)ai_health_object(ai);
    int ok = 0;
    if (!h) return 0;
    __try {
        *cur = *(const float *)(h + HEALTH_CUR);
        *max = *(const float *)(h + HEALTH_MAX);
        ok = *cur == *cur && *max == *max;
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_ai_heal(void *ai, float amount)
{
    if (e_kind(ai) == SH_SCRIPT_KIND_DEMON_PLAYER) {
        uint8_t *dh = demon_health_object(ai);
        int ok = 0;
        if (!dh || !(amount >= 0)) return 0;
        __try {
            float c = *(float *)(dh + HEALTH_CUR) + amount;
            float m = *(const float *)(dh + HEALTH_MAX);
            if (m > 0.0f && c > m) c = m;
            *(float *)(dh + HEALTH_CUR) = c;
            ok = 1;
        } __except (av_only(GetExceptionCode())) { ok = 0; }
        return ok;
    }
    {
        void *h = ai_health_object(ai);
        heal_fn heal = (heal_fn)vfn(h, HEALTH_HEAL_SLOT);
        int ok = 0;
        if (!heal || !(amount >= 0)) return 0;
        __try { heal(h, 0, amount, 0, 0); ok = 1; } __except (av_only(GetExceptionCode())) { ok = 0; }
        return ok;
    }
}

static int e_ai_set_health(void *ai, float value)
{
    if (e_kind(ai) == SH_SCRIPT_KIND_DEMON_PLAYER) {
        uint8_t *dh = demon_health_object(ai);
        int ok = 0;
        if (!dh || !(value >= 1.0f)) return 0;
        __try {
            if (value > *(float *)(dh + HEALTH_MAX)) {
                *(float *)(dh + HEALTH_MAX) = value;
                *(float *)(dh + 0x18u) = value;
                *(float *)(dh + 0x20u) = value;
            }
            *(float *)(dh + HEALTH_CUR) = value;
            ok = 1;
        } __except (av_only(GetExceptionCode())) { ok = 0; }
        return ok;
    }
    {
        uint8_t *h = (uint8_t *)ai_health_object(ai);
        int ok = 0;
        if (!h || !(value >= 1.0f)) return 0;
        __try {
            if (value < *(float *)(h + HEALTH_CUR)) *(float *)(h + HEALTH_CUR) = value;
            ok = 1;
        } __except (av_only(GetExceptionCode())) { ok = 0; }
        return ok;
    }
}

static char *e_anim_node(void *ai)
{
    void *web;
    const char *sub_at = NULL, *state_at = NULL;
    char *sub, *state, *out = NULL;
    if (!ai || e_kind(ai) != SH_SCRIPT_KIND_AI) return NULL;
    web = read_ptr(ai, AI_ANIMWEB);
    if (!web) return NULL;
    __try {
        short index = *(const short *)((const uint8_t *)ai + AI_ANIM_NODE);
        const uint8_t *node, *subwebs, *states;
        short si, ti;
        if (index < 0) return NULL;
        node = *(const uint8_t * const *)(*(const uint8_t * const *)((const uint8_t *)web + WEB_NODES) + (size_t)index * 8);
        if (!node) return NULL;
        si = *(const short *)(node + 2);
        ti = *(const short *)(node + 4);
        subwebs = *(const uint8_t * const *)((const uint8_t *)web + WEB_SUBWEBS);
        states = *(const uint8_t * const *)((const uint8_t *)web + WEB_STATES);
        if (si >= 0 && si < *(const int *)((const uint8_t *)web + WEB_SUBWEB_COUNT))
            sub_at = *(const char * const *)(subwebs + (size_t)si * WEB_SUBWEB_STRIDE + WEB_SUBWEB_NAME);
        if (ti >= 0 && ti < *(const int *)((const uint8_t *)web + WEB_STATE_COUNT))
            state_at = *(const char * const *)(states + (size_t)ti * 8);
    } __except (av_only(GetExceptionCode())) { return NULL; }
    sub = read_cstr_dup(sub_at);
    state = read_cstr_dup(state_at);
    if (state && state[0]) out = sh_textf("%s%s%s", sub ? sub : "", sub && sub[0] ? "/" : "", state);
    free(sub);
    free(state);
    return out;
}

/* The game's decl registry (idDeclManager), read through the anchor's rip-relative load and accepted only when its
 * vtable holds the register and type-by-name functions the signatures found; NULL otherwise. The one copy the
 * product keeps: the decl calls of every module use it (script_api_common.h). */
void *sh_script_decl_manager(void)
{
    int32_t displacement;
    void *r = NULL;
    void **vt;
    if (!g_decl_anchor || !g_decl_type || !g_decl_find) return NULL;
    __try {
        if (memcmp(g_decl_anchor + 0x10, "\x48\x8b\x0d", 3)) return NULL;
        memcpy(&displacement, g_decl_anchor + 0x13, 4);
        r = *(void **)(g_decl_anchor + 0x17 + displacement);
        if (!r) return NULL;
        vt = *(void ***)r;
        if (!vt || vt[7] != g_decl_register || vt[11] != (void *)g_decl_type) return NULL;
    } __except (av_only(GetExceptionCode())) { return NULL; }
    return r;
}

/* The decl manager of `type`, through the validated registry. */
static void *decl_manager(const char *type)
{
    void *r = sh_script_decl_manager(), *m = NULL;
    if (!r || !type) return NULL;
    __try { m = g_decl_type(r, type); } __except (av_only(GetExceptionCode())) { m = NULL; }
    return m;
}

void *sh_script_decl_type_manager(const char *type) { return decl_manager(type); }

static void *entitydef_manager(void)
{
    return decl_manager("entityDef");
}

void *sh_script_decl_find(const char *type, const char *name);

/* The loaded decl `name` of `type`, or NULL (the engine table's decl). */
static void *e_decl(const char *type, const char *name) { return sh_script_decl_find(type, name); }

void *sh_script_decl_find(const char *type, const char *name)
{
    void *manager, *decl = NULL;
    uint8_t state = 0xff;
    if (!type || !name || !(manager = decl_manager(type))) return NULL;
    __try { decl = g_decl_find(manager, name, 0); } __except (av_only(GetExceptionCode())) { decl = NULL; }
    if (!decl) return NULL;
    __try { state = *((const uint8_t *)decl + DECL_STATE); } __except (av_only(GetExceptionCode())) { state = 0xff; }
    return (state & 3) ? NULL : decl;
}

static void yaw_axis(float yaw, float axis[9])
{
    double r = (double)yaw * (3.14159265358979323846 / 180.0);
    float c = (float)cos(r), s = (float)sin(r);
    axis[0] = c;  axis[1] = s; axis[2] = 0;
    axis[3] = -s; axis[4] = c; axis[5] = 0;
    axis[6] = 0;  axis[7] = 0; axis[8] = 1;
}

/* Spawn an entityDef at a pose the way idTarget_Spawn::SpawnSingleEntity does: create, write spawnPosition and
 * spawnOrientation, finish (register, then CallSpawn, whose spawn subscriber records it for its mod), then "show". */
static void *e_spawn(const char *def, const float origin[3], float yaw, const char **why)
{
    void *gm = sh_entity_gamemgr(), *manager, *decl = NULL, *obj = NULL;
    uint8_t edit_args[32], state = 0xff;
    float pose[12];
    int ok = 0;
    *why = NULL;
    if (!g_create || !g_finish) { *why = "the game's spawn calls were not found in this executable"; return NULL; }
    if (!gm) { *why = "no map is running"; return NULL; }
    if (vfn(gm, GAME_CREATE_SLOT) != (void *)g_create || vfn(gm, GAME_FINISH_SLOT) != (void *)g_finish) {
        *why = "the game's spawn calls are not where this version of Snapmap+ expects them";
        return NULL;
    }
    manager = entitydef_manager();
    if (manager) { __try { decl = g_decl_find(manager, def, 0); } __except (av_only(GetExceptionCode())) { decl = NULL; } }
    if (!decl) { *why = "it is not an entityDef of this mod's build"; return NULL; }
    if ((*why = sh_script_api_spawn_refusal(decl)) != NULL) return NULL;
    __try { state = *((const uint8_t *)decl + DECL_STATE); } __except (av_only(GetExceptionCode())) { state = 0xff; }
    if (state & 3) { *why = (state & 1) ? "its entityDef failed to load" : "its entityDef is not loaded"; return NULL; }
    memset(edit_args, 0, sizeof edit_args);   /* the default edit-state arguments (VK 0x140342C30) */
    edit_args[4] = 1;
    edit_args[8] = 2;
    edit_args[12] = 0x01; edit_args[13] = 0x01;
    edit_args[17] = 0x01;
    memcpy(pose, origin, 3 * sizeof(float));
    yaw_axis(yaw, pose + 3);
    __try {
        obj = g_create(gm, decl, edit_args);
        if (obj) {
            memcpy((uint8_t *)obj + ENT_SPAWN_POSE, pose, sizeof pose);
            g_finish(gm, obj, -1, (unsigned long long)SH_SCRIPT_SPAWN_ID_NONE, -1, NULL);
            ok = 1;
        }
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    if (!ok) { *why = obj ? "the game failed while spawning it" : "the game did not create it"; return NULL; }
    (void)e_event(obj, "show", NULL, 0, NULL, 1);
    return obj;
}

static int e_trace_shape(const float from[3], const float to[3], void *clip, const float axis[9],
                         uint32_t ignore, sh_script_trace *out, uint32_t contents)
{
    void *gm = sh_entity_gamemgr();
    uint8_t result[TRACE_RESULT_SIZE];
    uint64_t handle = 0;
    int ok = 0;
    if (!gm || !g_trace) return 0;
    memset(result, 0, sizeof result);
    __try {
        g_trace((uint8_t *)gm + GAME_TRACES, &handle, result, from, to, clip, axis, contents, ignore, 0,
                "script trace", SH_SCRIPT_SPAWN_ID_NONE);
        ok = 1;
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    if (!ok) return 0;
    memcpy(&out->fraction, result, sizeof(float));
    memcpy(out->end, result + TRACE_END, sizeof out->end);
    memcpy(out->normal, result + TRACE_NORMAL, sizeof out->normal);
    memcpy(&out->hit_spawn_id, result + TRACE_HIT_ID, sizeof out->hit_spawn_id);
    return out->fraction == out->fraction;
}

static int e_trace(const float from[3], const float to[3], uint32_t ignore, sh_script_trace *out)
{
    return e_trace_shape(from, to, NULL, k_identity, ignore, out, TRACE_CONTENTS);
}

static int e_trace_as_demon(const float from[3], const float to[3], uint32_t ignore, sh_script_trace *out)
{
    return e_trace_shape(from, to, NULL, k_identity, ignore, out, TRACE_CONTENTS | TRACE_BLOCKS_DEMONS);
}

static int actor_sweep(void *ai, const float to[3], sh_script_trace *out, int landing)
{
    static const sh_rf_host *cached;
    static sh_rf_field bounds, masks, origin, axis;
    const sh_rf_host *h = sh_script_reflect_host();
    void *phys = read_ptr(ai, ENT_PHYSICS);
    float start[3], end[3], actor[3], axes[9];
    uint32_t mask;
    if (!ai || !phys || !h || !h->read || !h->body_clip || !e_origin(ai,actor)) return 0;
    if (landing && e_kind(ai)==SH_SCRIPT_KIND_PLAYER) {
        sh_rf_field obj;
        size_t offset=sh_rf_find_field(h,"idPlayer","physicsObj",&obj) ? obj.offset : 0x14e58u;
        if (phys != (const uint8_t *)ai + offset ||
            *(const int *)((const uint8_t *)phys+SH_PHYS_MOVE_TYPE_OFF)!=SH_MOVE_TYPE_NORMAL) return 0;
    } else if (e_kind(ai)!=SH_SCRIPT_KIND_AI || phys!=(const uint8_t *)ai+SH_AI_PHYSICS_OBJECT) return 0;
    if (cached != h) {
        if (!sh_rf_find_field(h,"idClipModel","bounds",&bounds) || bounds.size != 6*sizeof(float) ||
            !sh_rf_find_field(h,"idClipModel","origin",&origin) || origin.size != sizeof start ||
            !sh_rf_find_field(h,"idClipModel","axis",&axis) || axis.size != sizeof axes ||
            !sh_rf_find_field(h,"idPhysics_Actor","clipMasks",&masks) || masks.size != 2*sizeof mask) return 0;
        cached = h;
    }
    const uint8_t *clip = h->body_clip(h->ctx, phys, bounds.offset);
    if (!clip || !h->read(h->ctx, (const uint8_t *)phys + masks.offset, &mask, sizeof mask) ||
        !h->read(h->ctx, clip + origin.offset, start, sizeof start) ||
        !h->read(h->ctx, clip + axis.offset, axes, sizeof axes)) return 0;
    for (int k=0; k<3; ++k) end[k] = start[k] + (to[k] - actor[k]);
    /* Travel can cross disconnected worlds. Only sweep the actor's own
     * hull at the destination, preserving the clip's offset from its feet. */
    if (landing) {
        /* A short translation alone cannot detect a hull starting fully
         * inside a solid. Test the final overlap with the same native hull. */
        typedef void *(*contents_fn)(void *,uint64_t *,ph_trace *,const float *,void *,
                                     const float *,uint32_t,uint32_t,const char *);
        contents_fn contents=(contents_fn)sh_sig_address(SH_SIG_ClipContents);
        void *game=sh_entity_gamemgr();
        ph_trace overlap={0};
        uint64_t handle=0;
        if (!contents || !game || !mask || !clip[8]) return 0;
        contents((uint8_t *)game+GAME_TRACES,&handle,&overlap,end,(void *)clip,axes,mask,e_spawn_id(ai),"travel");
        if (overlap.contact.contents & mask) { out->fraction=0; return 1; }
        memcpy(start,end,sizeof start);
        start[2] += 0.125f;
    }
    if (!e_trace_shape(start, end, (void *)clip, axes, e_spawn_id(ai), out, mask)) return 0;
    for (int k=0; k<3; ++k) out->end[k] = actor[k] + (to[k] - actor[k]) * out->fraction;
    return 1;
}

static int e_sweep_body(void *actor, const float to[3], sh_script_trace *out)
{
    return actor_sweep(actor,to,out,0);
}

static int e_landing(void *actor, const float to[3], sh_script_trace *out)
{
    __try { return actor_sweep(actor,to,out,1); }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int e_game_time_ms(int *ms)
{
    void *gm = sh_entity_gamemgr();
    time_fn f = (time_fn)vfn(gm, GAME_TIME_SLOT);
    int ok = 0;
    if (!f) return 0;
    __try { *ms = f(gm, 1); ok = 1; } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_ground(const float pos[3], float out[3])
{
    return sh_script_api_ground_trace(e_trace, pos, out);
}

int sh_script_api_world_trace(const float from[3], const float to[3], float end[3], float normal[3])
{
    sh_script_trace t;
    float at[3], dir[3], len;
    int hop, i;
    memcpy(at, from, sizeof at);
    for (i = 0; i < 3; i++) dir[i] = to[i] - from[i];
    len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(len > 1e-3f)) return 0;
    for (i = 0; i < 3; i++) dir[i] /= len;
    for (hop = 0; hop < 4; hop++) {
        if (!e_trace(at, to, SH_SCRIPT_SPAWN_ID_NONE, &t) || !(t.fraction < 1.0f)) return 0;
        if (t.hit_spawn_id == SH_SCRIPT_SPAWN_ID_WORLD) {
            memcpy(end, t.end, 3 * sizeof(float));
            memcpy(normal, t.normal, 3 * sizeof(float));
            return 1;
        }
        for (i = 0; i < 3; i++) at[i] = t.end[i] + dir[i] * 4.0f;   /* past a player or a demon */
    }
    return 0;
}

/* The game's own difficulty (idGameLocal +0x670), only when the live vtable
 * holds the function the signature found. */
static int e_difficulty(int *level)
{
    void *gm = sh_entity_gamemgr();
    int ok = 0, v = 0;
    if (!gm || !g_difficulty || vfn(gm, GAME_DIFFICULTY_SLOT) != (void *)g_difficulty) return 0;
    __try { v = g_difficulty(gm); ok = 1; } __except (av_only(GetExceptionCode())) { ok = 0; }
    if (!ok || v < 0 || v > 4) return 0;
    *level = v;
    return 1;
}

/* Synchronous KD-tree bounds query via idClip::ClipModelsTouchingBounds (VK 0x14162BA30 / GL 0x14162CAD0).
 * Reads spawnId (+0x48) and world absBounds (+0x18) from each returned idClipModel. Caller deduplicates. */
static int e_touching_bounds(const float mins[3], const float maxs[3], uint32_t content_mask,
                             sh_script_bounds_hit *out, int max_hits)
{
    void *gm = sh_entity_gamemgr();
    void *cms[CLIP_TOUCHING_CAP];
    float bounds[6];
    int cap, count = -1, written = 0, i;
    if (!gm || !g_clip_touching || !mins || !maxs || !out || max_hits <= 0) return -1;
    cap = max_hits < CLIP_TOUCHING_CAP ? max_hits : CLIP_TOUCHING_CAP;
    bounds[0] = mins[0]; bounds[1] = mins[1]; bounds[2] = mins[2];
    bounds[3] = maxs[0]; bounds[4] = maxs[1]; bounds[5] = maxs[2];
    __try {
        count = g_clip_touching((uint8_t *)gm + GAME_TRACES, bounds, content_mask, cms, cap);
    } __except (av_only(GetExceptionCode())) {
        return -1;
    }
    if (count < 0) return 0;
    if (count > cap) count = cap;
    for (i = 0; i < count; i++) {
        const uint8_t *cm = (const uint8_t *)cms[i];
        uint32_t sid = SH_SCRIPT_SPAWN_ID_NONE;
        float ab[6];
        int ok = 0;
        if (!cm) continue;
        __try {
            sid = *(const uint32_t *)(cm + CLIP_MODEL_SPAWN_ID);
            memcpy(ab, cm + CLIP_MODEL_ABS_BOUNDS, sizeof ab);
            ok = 1;
        } __except (av_only(GetExceptionCode())) {
            ok = 0;
        }
        if (!ok || sid == SH_SCRIPT_SPAWN_ID_NONE || sid == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        out[written].spawn_id = sid;
        memcpy(out[written].mins, ab, 3 * sizeof(float));
        memcpy(out[written].maxs, ab + 3, 3 * sizeof(float));
        written++;
    }
    return written;
}

/* Live idGameTimeManagerLocal pointer via idGameLocal::GetTimeManager (+0x1F0), verified against all resolved
 * time-manager vtable slots so we never jump to an unexpected build layout. */
static void *time_manager_verified(void)
{
    void *gm = sh_entity_gamemgr();
    vfn0r_fn get_mgr;
    void *mgr = NULL;
    if (!gm || !g_time_reset || !g_time_set_scale || !g_time_get_scale || !g_time_start_slowmo || !g_time_exit_slowmo)
        return NULL;
    get_mgr = (vfn0r_fn)vfn(gm, GAME_TIME_MGR_SLOT);
    if (!get_mgr) return NULL;
    __try { mgr = get_mgr(gm); } __except (av_only(GetExceptionCode())) { mgr = NULL; }
    if (!mgr) return NULL;
    if (vfn(mgr, TIME_MGR_RESET_SLOT) != (void *)g_time_reset ||
        vfn(mgr, TIME_MGR_SET_SCALE_SLOT) != (void *)g_time_set_scale ||
        vfn(mgr, TIME_MGR_GET_SCALE_SLOT) != (void *)g_time_get_scale ||
        vfn(mgr, TIME_MGR_START_SLOW_SLOT) != (void *)g_time_start_slowmo ||
        vfn(mgr, TIME_MGR_EXIT_SLOW_SLOT) != (void *)g_time_exit_slowmo)
        return NULL;
    return mgr;
}

static int e_time_get_scale(float *out_scale)
{
    void *mgr = time_manager_verified();
    float s = 1.0f;
    int ok = 0;
    if (!mgr || !out_scale) return 0;
    __try { s = g_time_get_scale(mgr, TIME_GROUP_GAME); ok = isfinite(s); }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    if (ok) *out_scale = s;
    return ok;
}

static int e_time_set_scale(float scale)
{
    void *mgr = time_manager_verified();
    int ok = 0;
    if (!mgr || !isfinite(scale) || !(scale > 0.0f)) return 0;
    __try { g_time_set_scale(mgr, scale, TIME_GROUP_GAME); ok = 1; }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_time_start_slowmo(float scale, float ease_in_sec, float duration_sec, float ease_out_sec)
{
    void *mgr = time_manager_verified();
    sh_slowmo_parms p;
    int ok = 0;
    if (!mgr || !isfinite(scale) || !(scale > 0.0f)) return 0;
    p.ease_in_sec = ease_in_sec > 0.0f ? ease_in_sec : 0.0f;
    p.duration_sec = duration_sec > 0.0f ? duration_sec : 0.0f;
    p.ease_out_sec = ease_out_sec > 0.0f ? ease_out_sec : 0.0f;
    p.time_scale = scale;
    p.time_scale_table = NULL;
    __try { g_time_start_slowmo(mgr, &p); ok = 1; }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int e_time_exit_slowmo(void)
{
    void *mgr = time_manager_verified();
    int ok = 0;
    if (!mgr) return 0;
    __try { g_time_exit_slowmo(mgr); ok = 1; }
    __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* Immediately cancels slow-motion, zeroes ease-out/duration ramps, and snaps gameplay time groups 1 and 2 back
 * to 1.0f without resetting the live group-0 game clock. Safe at map_end, reload, and mid-map reset_time(). */
static int e_time_reset(void)
{
    void *mgr = time_manager_verified();
    sh_slowmo_parms instant = { 0.0f, 0.0f, 0.0f, 1.0f, NULL };
    int ok = 0;
    if (!mgr) return 0;
    __try {
        g_time_start_slowmo(mgr, &instant);
        g_time_exit_slowmo(mgr);
        g_time_set_scale(mgr, 1.0f, TIME_GROUP_GAME);
        g_time_set_scale(mgr, 1.0f, TIME_GROUP_SYNC);
        ok = 1;
    } __except (av_only(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* The entity's class is `name` or descends from it, by the game's own type information. */
static int e_is_class(void *ent, const char *name)
{
    const char *cls = sh_script_reflect_class_of(ent);
    if (!cls) return -1;
    return sh_script_reflect_is_a(cls, name) ? 1 : 0;
}

static void *e_vtable_of(void *ent) { return ent ? read_ptr(ent, 0) : NULL; }

/* idDeclEntityDef +0x58: the inherit name the parse stores as an interned pointer (finding
 * entitydef-record-class-and-inherit-are-interned-pool-pointers-13954591). */
#define ENTITYDEF_INHERIT 0x58u
static int e_decl_inherit(void *decl, char *out, size_t cap)
{
    const char *name;
    if (!decl || !out || !cap) return 0;
    out[0] = 0;
    name = (const char *)read_ptr(decl, ENTITYDEF_INHERIT);
    return !name || read_cstr(name, out, cap);
}

/* ---- the console: a mod's print, warning, stop and census lines reach the game console through the engine's
 * Printf at level 1, the level every console shows (levels 3 to 5 are dropped below the developer threshold and
 * level 2 is gated by a flag: finding printf-levels-...-13954591). */
static void console_sink(void *context, int level, const char *line)
{
    (void)context;
    (void)level;
    if (line && line[0]) sh_printf("%s\n", line);
}

static sig_result g_api_sig[API_SIG_ALL];

/* ---- singletons (sh_script_set_singleton_resolver): the global's slot, once; then at every call the root it holds,
 * its class, and the members of the path, each an embedded member (an offset) or a pointer (one read). The steps
 * come from reflection once per process; the object is never kept. */
#define SINGLETON_STEPS 8
typedef struct {
    const sh_script_singleton *s;
    int state;                        /* 0 not tried, 1 ready, -1 refused (logged once) */
    const uint8_t *slot;              /* the global */
    uint32_t off[SINGLETON_STEPS];
    unsigned char ptr[SINGLETON_STEPS];
    int nsteps;
    uintptr_t root_vt;                /* the root vtable that passed the class check */
} singleton_cache;
static singleton_cache g_single[SH_API_KIND_COUNT];

static int singleton_prepare(singleton_cache *c)
{
    const sh_rf_host *host = sh_script_reflect_host();
    char cls[128], part[128];
    const char *p;
    glb_status st = GLB_UNKNOWN_NAME;
    c->slot = g_base ? (const uint8_t *)glb_resolve(g_base, c->s->global, &st) : NULL;
    if (!c->slot) {
        api_log("Mod scripts: the engine global %s was not found in this executable, so %s calls answer nothing.",
                c->s->global, SH_API_KINDS[c->s->kind].label);
        return -1;
    }
    if (!host) return 0;                                 /* the game's types answer once a map is up: try again */
    _snprintf_s(cls, sizeof cls, _TRUNCATE, "%s", c->s->root_class);
    c->nsteps = 0;
    for (p = c->s->path; p && *p; ) {
        sh_rf_field f;
        size_t n = strcspn(p, ".");
        if (n >= sizeof part || c->nsteps == SINGLETON_STEPS) return -1;
        memcpy(part, p, n);
        part[n] = 0;
        if (!sh_rf_find_field(host, cls, part, &f)) {
            api_log("Mod scripts: %s has no member %s, so %s calls answer nothing.", cls, part,
                    SH_API_KINDS[c->s->kind].label);
            return -1;
        }
        c->off[c->nsteps] = f.offset;
        c->ptr[c->nsteps] = f.ops && !strcmp(f.ops, "*");
        if (f.ops && f.ops[0] && !c->ptr[c->nsteps]) {
            api_log("Mod scripts: %s.%s is a %s%s, which a singleton path cannot cross.", cls, part, f.type, f.ops);
            return -1;
        }
        c->nsteps++;
        _snprintf_s(cls, sizeof cls, _TRUNCATE, "%s", f.type);
        p += n;
        if (*p == '.') p++;
    }
    if (strcmp(cls, SH_API_KINDS[c->s->kind].engine_class) && !sh_script_reflect_is_a(cls, SH_API_KINDS[c->s->kind].engine_class)) {
        api_log("Mod scripts: the path %s of %s ends at a %s, not a %s.", c->s->path ? c->s->path : "", c->s->root_class,
                cls, SH_API_KINDS[c->s->kind].engine_class);
        return -1;
    }
    return 1;
}

static void *e_singleton(const sh_script_singleton *s, const char **class_name)
{
    singleton_cache *c;
    uint8_t *obj = NULL;
    uintptr_t vt;
    int i, ok = 1;
    if (!s || s->kind < 0 || s->kind >= SH_API_KIND_COUNT) return NULL;
    c = &g_single[s->kind];
    if (c->s != s) { memset(c, 0, sizeof *c); c->s = s; }
    if (c->state == 0) c->state = singleton_prepare(c);
    if (c->state != 1) return NULL;
    __try {
        obj = s->deref ? *(uint8_t *const *)c->slot : (uint8_t *)c->slot;
        if (obj) {
            vt = *(const uintptr_t *)obj;
            if (vt != c->root_vt) {                      /* a root not yet checked: its class, by reflection */
                const char *cls = sh_script_reflect_class_of(obj);
                if (!cls) {
                    if (!sh_rtti_classes() && g_base) sh_rtti_build(g_base, (uintptr_t)g_base);
                    cls = sh_rtti_class_of(*(const void *const **)obj);
                }
                if (!cls || (strcmp(cls, s->root_class) && !sh_script_reflect_is_a(cls, s->root_class) &&
                             !sh_rtti_is_a(cls, s->root_class))) ok = 0;
                else c->root_vt = vt;
            }
            for (i = 0; ok && obj && i < c->nsteps; i++)
                obj = c->ptr[i] ? *(uint8_t *const *)(obj + c->off[i]) : obj + c->off[i];
        }
    } __except (av_only(GetExceptionCode())) { obj = NULL; }
    if (!ok || !obj) return NULL;
    if (class_name) *class_name = SH_API_KINDS[s->kind].engine_class;
    return obj;
}

int sh_script_api_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    static const sh_script_engine engine = {
        e_resolve, e_spawn_id, e_slots, e_slot_spawn_id, e_kind, e_origin, e_axis, e_place, e_def_name, e_event,
        e_ai_health, e_ai_heal, e_ai_set_health, e_anim_node, e_spawn, e_trace, e_game_time_ms, e_ground,
        e_difficulty, e_tag, e_event_format, e_trace_as_demon, e_event_flags, e_decl, sh_script_hud_text, e_bounds_center,
        e_body_axis, e_spawn_ids, e_affiliation, e_tag_pose, e_entity_def,
        NULL, /* Native joint events enqueue changes for a later animation frame. */
        sh_script_hooks_record_live, e_set_faction_name, e_joint_snapshot, e_sweep_body, e_animation_sample,
        e_pose_bind, e_pose_publish, e_pose_unbind, e_is_class, sh_script_reflect_class_of, e_touching_bounds,
        e_time_get_scale, e_time_set_scale, e_time_start_slowmo, e_time_exit_slowmo, e_time_reset,
        sh_entity_local_player, e_vtable_of, e_decl_inherit, e_landing
    };
    sig_result *own = g_api_sig, lookup;
    int i, usable = 1;
    if (!module_base) return 0;
    g_base = module_base;
    /* Every signature is its own: one that did not resolve turns off only what needs it (no all-or-nothing). */
    for (i = 0; i < API_SIG_ALL; i++)
        if (sh_sig_resolve_id(module_base, API_SIG_ID[i], &own[i]) != SIG_OK) {
            own[i].status = own[i].status == SIG_OK ? SIG_NOT_FOUND : own[i].status;
            own[i].addr = 0;
        }
    g_set_faction_name = own[API_SIG_FACTION_NAME].status == SIG_OK
                       ? (void (*)(void *, const void *const *))own[API_SIG_FACTION_NAME].addr : NULL;
    for (i = 0; i < API_SIG_COUNT; i++)
        if (own[i].status != SIG_OK) {
            api_log("Mod scripts: the game function %s was not found in this executable, so the script calls that "
                    "run game events or trace answer nothing.", sh_sig_name(API_SIG_ID[i]));
            usable = 0;
        }
    if (sh_sig_resolve_id(module_base, SH_SIG_ScriptSpawnIdLookup, &lookup) != SIG_OK) {
        api_log("Mod scripts: the game's entity lookup was not found in this executable, so the script calls on "
                "entities answer nothing.");
        lookup.addr = 0;
        usable = 0;
    }
    g_vt_ai = SH_RVA(0x2035B30u, 0x204F900u) ? (uintptr_t)module_base + SH_RVA(0x2035B30u, 0x204F900u) : 0;
    g_vt_player = SH_RVA(0x22A1298u, 0x22BAFC8u) ? (uintptr_t)module_base + SH_RVA(0x22A1298u, 0x22BAFC8u) : 0;
    g_vt_health = SH_RVA(0x2035820u, 0x204F5F0u) ? (uintptr_t)module_base + SH_RVA(0x2035820u, 0x204F5F0u) : 0;
    if (!g_vt_ai || !g_vt_player || !g_vt_health)
        api_log("Mod scripts: this executable is not the game build Snapmap+ supports, so the script calls that read "
                "a demon's health or kind answer nothing.");
    g_process = own[API_SIG_PROCESS].status == SIG_OK ? (process_fn)own[API_SIG_PROCESS].addr : NULL;
    g_post = own[API_SIG_POST].status == SIG_OK ? (post_fn)own[API_SIG_POST].addr : NULL;
    g_clear = own[API_SIG_CLEAR].status == SIG_OK ? (clear_fn)own[API_SIG_CLEAR].addr : NULL;
    g_arg_entity = own[API_SIG_ENTITY].status == SIG_OK ? (arg_entity_fn)own[API_SIG_ENTITY].addr : NULL;
    g_trace = own[API_SIG_TRACE].status == SIG_OK ? (trace_fn)own[API_SIG_TRACE].addr : NULL;
    if (own[API_SIG_DIFFICULTY].status == SIG_OK)
        g_difficulty = (difficulty_fn)own[API_SIG_DIFFICULTY].addr;
    else
        api_log("Mod scripts: the game's difficulty was not found in this executable, so difficulty() answers nil.");
    if (own[API_SIG_TAG_FIND].status == SIG_OK && own[API_SIG_TAG_WORLD].status == SIG_OK) {
        g_tag_find = (tag_find_fn)own[API_SIG_TAG_FIND].addr;
        g_tag_world = (tag_world_fn)own[API_SIG_TAG_WORLD].addr;
    } else
        api_log("Mod scripts: the game's md6Def tag lookup was not found in this executable, so calls that take a "
                "tag name find joints only.");
    if (own[API_SIG_CLIP_TOUCHING].status == SIG_OK)
        g_clip_touching = (clip_touching_fn)own[API_SIG_CLIP_TOUCHING].addr;
    else
        api_log("Mod scripts: the game's bounds overlap query was not found in this executable, so overlap_box, "
                "overlap_sphere and sweep_capsule answer empty.");
    if (own[API_SIG_TIME_RESET].status == SIG_OK && own[API_SIG_TIME_SET_SCALE].status == SIG_OK &&
        own[API_SIG_TIME_GET_SCALE].status == SIG_OK && own[API_SIG_TIME_START_SLOWMO].status == SIG_OK &&
        own[API_SIG_TIME_EXIT_SLOWMO].status == SIG_OK) {
        g_time_reset = (time_reset_fn)own[API_SIG_TIME_RESET].addr;
        g_time_set_scale = (time_set_scale_fn)own[API_SIG_TIME_SET_SCALE].addr;
        g_time_get_scale = (time_get_scale_fn)own[API_SIG_TIME_GET_SCALE].addr;
        g_time_start_slowmo = (time_start_slowmo_fn)own[API_SIG_TIME_START_SLOWMO].addr;
        g_time_exit_slowmo = (time_exit_slowmo_fn)own[API_SIG_TIME_EXIT_SLOWMO].addr;
    } else
        api_log("Mod scripts: the game's time manager was not found in this executable, so time_scale, "
                "start_slow_motion and stop_slow_motion are unavailable.");
    g_lookup = (void *)lookup.addr;
    /* spawning: the idTarget_Spawn create and finish calls and the decl registry */
    g_decl_anchor = (const uint8_t *)sig_pointer(results, count, "DeclRegistryAnchor");
    g_decl_register = sig_pointer(results, count, "DeclRegisterFile");
    g_decl_type = (type_fn)sig_pointer(results, count, "DeclTypeByName");
    g_decl_find = (find_decl_fn)sig_pointer(results, count, "DeclFind");
    {
        sig_result r;
        if (sh_sig_resolve_id(module_base, SH_SIG_SceneCreateEntity, &r) == SIG_OK) g_create = (create_fn)r.addr;
        if (sh_sig_resolve_id(module_base, SH_SIG_SceneFinishSpawn, &r) == SIG_OK) g_finish = (finish_fn)r.addr;
    }
    if (!g_create || !g_finish || !g_decl_anchor || !g_decl_register || !g_decl_type || !g_decl_find) {
        g_create = NULL;
        g_finish = NULL;
        api_log("Mod scripts: the game's spawn calls were not found in this executable, so spawn() answers nil.");
    }
    sh_script_hud_bind(results, count);
    sh_script_api_set_engine(&engine);
    sh_script_api_register();
    sh_script_set_signature_check(sh_sig_available, sh_sig_name);   /* the boot's resolution of every table */
    sh_script_set_singleton_resolver(e_singleton);
    sh_script_set_console(console_sink, NULL);
    sh_script_source_set_data(package_read);
    if (sh_host_identity())
        sh_script_set_platform(sh_host_renderer_name(), sh_host_identity()->steam_build,
                               sh_strids_locale, sh_strids_label);
    backend_log(usable ? "SCRIPTS: entity, animation, world and time calls resolved"
                       : "SCRIPTS: entity, animation, world and time calls partly resolved (see the lines above)");
    return usable;
}

#endif /* SH_SCRIPT_PURE */
