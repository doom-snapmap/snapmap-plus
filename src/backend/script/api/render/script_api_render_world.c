/* Play render world, game-thread calls only. Layouts verified on both 13954591 images. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "render_world.h"
#include "render_options.h"
#include "../../script_api_reflect.h"
#include "../../script_policy.h"

static sh_render_engine re;
typedef unsigned char byte_t;
#define AT(p, offset, type) (*(type *)((byte_t *)(p) + (offset)))
#define SLOT(p, i) ((p) && *(void ***)(p) ? (*(void ***)(p))[i] : NULL)

static int answer(lua_State *L, int ok) { lua_pushboolean(L, ok); return 1; }
static int missing(lua_State *L) { lua_pushnil(L); return 1; }
static int vector(lua_State *L, const float *v, int n)
{
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; ++i) {
        lua_pushnumber(L, v[i]);
        lua_rawseti(L, -2, i+1);
    }
    return 1;
}

static byte_t *game(void) { return re.game ? re.game() : NULL; }
static byte_t *world(void)
{
    byte_t *gm = game();
    return gm ? AT(gm, 0x285bf0, byte_t *) : NULL;
}
static byte_t *areas(byte_t *rw)
{
    return rw && re.area_offset ? AT(rw, re.area_offset, byte_t *) : NULL;
}

/* Slot 76 calls Error6 for a bad portal. Test the original Lua integer
 * before narrowing, including on undo if the render world was replaced. */
static byte_t *portal(byte_t *rw, lua_Integer index)
{
    byte_t *a = areas(rw);
    if (!a || index < 0 || index >= AT(a, 0x70, int)) return NULL;
    byte_t *list = AT(a, 0x68, byte_t *);
    return list ? list + 32 * index : NULL;
}

static int l_portal_data(lua_State *L)
{
    lua_Integer i = luaL_checkinteger(L, 1), side = luaL_optinteger(L, 2, 0);
    byte_t *rw = world(), *p = portal(rw, i);
    if (!p || side < 0 || side > 1) return missing(L);
    byte_t *opening = AT(p, side * 8, byte_t *), *a = areas(rw);
    if (!opening || !AT(a, 0x50, byte_t *)) return missing(L);
    int into = AT(opening, 0, int);
    if (into < 0 || into >= AT(a, 0x58, int)) return missing(L);
    byte_t *area = AT(a, 0x50, byte_t *) + (size_t)into * 0xb8;
    /* Give reflection a root for each otherwise unreachable record. Never
     * return a pointer or allow a caller to walk the linked portal graph. */
    lua_createtable(L, 0, 3);
    sh_script_reflect_get(L, p, "doublePortal_t", "blockingBits", "portal_data", NULL);
    lua_setfield(L, -2, "blocking_bits");
    sh_script_reflect_get(L, opening, "portalOpening_t", "intoArea", "portal_data", NULL);
    lua_setfield(L, -2, "into_area");
    sh_script_reflect_get(L, area, "portalArea_t", "areaNum", "portal_data", NULL);
    lua_setfield(L, -2, "area");
    return 1;
}

static void read_bounds(lua_State *L, const char *call, float box[6])
{
    sh_script_api_check_vec(L, 1, call, "minimum", box);
    sh_script_api_check_vec(L, 2, call, "maximum", box+3);
    for (int j = 0; j < 3; ++j) if (box[j] > box[j+3])
        sh_script_refuse(L, "%s needs minimum coordinates no greater than the maximum", call);
}

static int area_query(lua_State *L, int find)
{
    typedef int (*query)(void *, const float *);
    float v[6];
    if (find) read_bounds(L, "find_portal", v);
    else sh_script_api_check_vec(L, 1, "area_at", "a position", v);
    byte_t *rw = world();
    query fn = (query)SLOT(rw, find ? 75 : 74);
    int i = fn && areas(rw) ? fn(rw, v) : -1;
    if (i < 0 || (find && !portal(rw, i))) return missing(L);
    lua_pushinteger(L, i);
    return 1;
}

static int l_area_at(lua_State *L) { return area_query(L, 0); }
static int l_find_portal(lua_State *L) { return area_query(L, 1); }

static int l_trace_visible(lua_State *L)
{
    typedef unsigned char (*trace_fn)(void *, void *, const float *, const float *);
    float a[3], b[3];
    __declspec(align(16)) float hit[16] = {0};
    sh_script_api_check_vec(L, 1, "trace_visible", "start", a);
    sh_script_api_check_vec(L, 2, "trace_visible", "finish", b);
    int report = render_flag(L, render_opts(L, 3), "include_miss", 0);
    void *rw = world();
    trace_fn trace = (trace_fn)SLOT(rw, 63);
    if (!trace) return missing(L);
    int ok = trace(rw, hit, a, b);
    if (!ok && !report) return missing(L);
    lua_createtable(L, 0, 4);
    lua_pushboolean(L, ok); lua_setfield(L, -2, "hit");
    lua_pushnumber(L, hit[0]); lua_setfield(L, -2, "fraction");
    sh_script_api_push_vec(L, hit+1); lua_setfield(L, -2, "position");
    if (ok) { sh_script_api_push_vec(L, hit+4); lua_setfield(L, -2, "normal"); }
    return 1;
}

/* Numeric renderParm declarations have an assigned store slot at +0x68.
 * A declaration list index is different, so resolve by the stored slot. */
static byte_t *parm_decl(lua_State *L, int arg)
{
    const sh_script_engine *e = sh_script_api_engine();
    byte_t *d = NULL;
    if (lua_type(L, arg) == LUA_TNUMBER) {
        lua_Integer slot = luaL_checkinteger(L, arg);
        byte_t *list = re.decl_list ? re.decl_list("renderParm", NULL) : NULL;
        if (!list || slot < 0 || slot >= 0x940) return NULL;
        byte_t **items = AT(list, 0x20, byte_t **);
        for (int i = 0; items && i < AT(list, 0x28, int); ++i) {
            byte_t *p = items[i];
            if (p && !(p[0x2c] & 3) && AT(p, 0x68, int) == slot && !AT(p, 0x6c, int)) { d = p; break; }
        }
    } else {
        const char *name = sh_script_api_check_text(L, arg, "render_parm", "a renderParm name", SH_SCRIPT_TEXT_ANY);
        if (e && e->decl) d = e->decl("renderParm", name);
    }
    /* The store's slot masks start at +38000, after 0x940 vec4s at +0x70. */
    return d && !AT(d, 0x6c, int) && (unsigned)AT(d, 0x68, int) < 0x940 ? d : NULL;
}

/* The rp command loads the active store through a replaceable pointer slot. */
static byte_t *global_store(void)
{
    return re.store && *re.store ? **re.store : NULL;
}

static float *global_value(byte_t *d)
{
    byte_t *store = global_store();
    return d && store ? (float *)(store + 0x70 + AT(d, 0x68, int)*16) : NULL;
}

static byte_t *model_of(lua_State *L, const char *call)
{
    typedef byte_t **(*get_fn)(void *);
    void *ent = sh_script_api_entity(L, 1, call, NULL);
    get_fn get = (get_fn)SLOT(ent, 28);
    byte_t **slot = get ? get(ent) : NULL;
    return slot ? *slot : NULL;
}

static int l_opacity(lua_State *L)
{
    byte_t *model = model_of(L, "opacity");
    if (!model) return missing(L);
    lua_pushnumber(L, AT(model, 0x174, float));
    return 1;
}

static int l_render_parm(lua_State *L)
{
    byte_t *d = parm_decl(L, 2), *model = model_of(L, "render_parm");
    if (!model || !d) return missing(L);
    byte_t *block = model + 0x1b0, *ops = AT(block, 0, byte_t *);
    float *values = AT(block, 0x18, float *);
    int count = AT(block, 8, int);
    if (!ops || !values || count < 1 || count > AT(block, 12, int)) return missing(L);
    for (int i = count-1; i >= 0; --i) {
        if (AT(ops, (size_t)i*8+2, int16_t) == AT(d, 0x68, int)) {
            if ((ops[i*8] & 31) > 3) return missing(L);
            return vector(L, values + i*4, 4);
        }
    }
    return missing(L);
}

static int l_environment(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    char name[1024];
    if (lua_getfield(L, LUA_REGISTRYINDEX, "sh.sdk.environment") == LUA_TNIL) return 1;
    void *em = sh_script_api_entity(L, lua_gettop(L), "environment", NULL);
    if (!em || !e || !e->def_name || !e->def_name(em, name, sizeof name)) return missing(L);
    const char *local = strstr(name, "mods/");
    if (local && !strncmp(local+5, sh_script_salt(L), strlen(sh_script_salt(L)))) {
        local = strchr(local+5, '/');
        if (local) { lua_pushstring(L, local+1); return 1; }
    }
    lua_pushstring(L, name);
    return 1;
}

static int l_parm(lua_State *L)
{
    float *v = global_value(parm_decl(L, 1));
    return v ? vector(L, v, 4) : missing(L);
}

/* One baseline per portal, parm or light, shared until the last writer
 * closes. A mod's script can stop before another mod using the same item. */
enum property { PORTAL, GLOBAL, ON, POWER, COLOR, RADIUS };
typedef struct change {
    struct change *next;
    enum property prop;
    void *owner;
    uint32_t key;
    float before[4];
    unsigned bits;
    unsigned writers;
} change;
typedef struct writer {
    struct writer *next;
    change *item;
    char salt[SH_SCRIPT_SALT_CAP];
} writer;
static change *changes;
static writer *writers;

static int light_read(byte_t *ent, enum property prop, float *v)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!ent || !e || !e->is_class || e->is_class(ent, "idLight") != 1) return 0;
    int snap = e->is_class(ent, "idSnapMapGameEntity_Light");
    if (snap < 0) return 0;
    switch (prop) {
    case ON:
        if (snap) *v = ent[0xf78] ? 1.f : 0.f;
        else {
            const float *c = (const float *)(ent + 0xc88);
            *v = (c[0] != 0 || c[1] != 0 || c[2] != 0) ? 1.f : 0.f;
        }
        break;
    case POWER: *v = AT(ent, snap ? 0xf74 : 0xc98, float); break;
    case COLOR: memcpy(v, ent + (snap ? 0xf64 : 0xc88), 16); break;
    case RADIUS: memcpy(v, ent + 0xc9c, 12); break;
    default: return 0;
    }
    return 1;
}

static int light_apply(byte_t *ent, enum property prop, const float *v)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!ent || !re.active || !e || !e->is_class || e->is_class(ent, "idLight") != 1 || !AT(ent, 0xea8, void *))
        return 0;
    int snap = e->is_class(ent, "idSnapMapGameEntity_Light");
    if (snap < 0) return 0;
    if (prop == ON) {
        if (snap && re.snap_on) re.snap_on(ent, *v != 0);
        else if (!snap && re.light_enable && re.light_disable) (*v ? re.light_enable : re.light_disable)(ent);
        else return 0;
    } else if (prop == POWER) {
        if (snap && re.snap_intensity) re.snap_intensity(ent, *v);
        else if (!snap && re.light_power) re.light_power(ent, *v);
        else return 0;
    } else if (prop == COLOR) {
        typedef void (*color_fn)(void *, const float *);
        color_fn set = (color_fn)SLOT(ent, 35);
        if (!set) return 0;
        set(ent, v);
    } else {
        sh_script_earg args[3];
        for (int i = 0; i < 3; ++i) args[i] = sh_script_earg_float(v[i]);
        if (!sh_script_api_event(ent, "setRadiusXYZ", args, 3, NULL)) return 0;
    }
    re.active(ent, 8);
    return 1;
}

static int set_bits(byte_t *rw, lua_Integer index, unsigned bits)
{
    typedef void (*set_fn)(void *, int, unsigned);
    byte_t *p = portal(rw, index);
    set_fn set = (set_fn)SLOT(rw, 76);
    if (!p || !set || !AT(p, 8, void *) || !AT(areas(rw), 0x50, void *)) return 0;
    int area = AT(AT(p, 8, byte_t *), 0, int);
    if (area < 0 || area >= AT(areas(rw), 0x58, int)) return 0;
    set(rw, (int)index, bits);
    return 1;
}

static int restore_change(void *object)
{
    writer *w = object, **link = &writers;
    change *c = w->item, **entry = &changes;
    const sh_script_engine *e = sh_script_api_engine();
    int ok = 1;
    while (*link != w) link = &(*link)->next;
    *link = w->next;
    free(w);
    if (--c->writers) return 1;
    while (*entry != c) entry = &(*entry)->next;
    *entry = c->next;
    if (c->prop == PORTAL) {
        if (world() == c->owner) ok = set_bits(c->owner, c->key, c->bits);
    } else if (c->prop == GLOBAL) {
        if (global_value(c->owner) && re.global_set) re.global_set(global_store(), c->owner, c->before);
        else ok = 0;
    } else {
        void *ent = e && e->resolve ? e->resolve(c->key) : NULL;
        if (ent) ok = light_apply(ent, c->prop, c->before);
    }
    free(c);
    return ok;
}

static int remember(lua_State *L, enum property prop, void *owner, uint32_t key, const float *v, unsigned bits)
{
    const char *salt = sh_script_salt(L);
    change *c;
    for (c = changes; c; c = c->next)
        if (c->prop == prop && c->owner == owner && c->key == key) break;
    for (writer *p = writers; p; p = p->next)
        if (p->item == c && !strcmp(p->salt, salt)) return 1;
    writer *w = calloc(1, sizeof *w);
    if (!w) return 0;
    if (!c) {
        c = calloc(1, sizeof *c);
        if (!c) { free(w); return 0; }
        c->owner = owner;
        c->prop = prop;
        c->key = key;
        c->bits = bits;
        if (v) memcpy(c->before, v, sizeof c->before);
    }
    int cls = prop <= GLOBAL ? SH_API_TEARDOWN_ENVIRONMENT : SH_API_TEARDOWN_ENTITY;
    if (!sh_script_teardown_track(cls, salt, restore_change, w)) {
        if (!c->writers) free(c);
        free(w);
        return 0;
    }
    if (!c->writers++) { c->next = changes; changes = c; }
    w->item = c;
    strcpy_s(w->salt, sizeof w->salt, salt);
    w->next = writers;
    writers = w;
    return 1;
}

static int l_portal_state(lua_State *L)
{
    byte_t *p = portal(world(), luaL_checkinteger(L, 1));
    if (!p) return missing(L);
    lua_pushinteger(L, AT(p, 0x10, unsigned));
    return 1;
}

static int l_set_portal_state(lua_State *L)
{
    lua_Integer i = luaL_checkinteger(L, 1), bits = luaL_checkinteger(L, 2);
    byte_t *rw = world(), *p = portal(rw, i);
    if (!p || bits < 0 || bits > 7) return answer(L, 0);
    return answer(L, remember(L, PORTAL, rw, (uint32_t)i, NULL, AT(p, 0x10, unsigned)) &&
                     set_bits(rw, i, (unsigned)bits));
}

static int l_set_parm(lua_State *L)
{
    float v[4];
    int n = lua_istable(L, 2) ? (int)lua_rawlen(L, 2) : 1;
    if (n < 1 || n > 4) return sh_script_refuse(L, "render.set_parm needs one to four numbers");
    for (int j = 0; j < n; ++j) v[j] = lua_istable(L, 2) ? render_at(L, 2, j+1) : render_number(L, 2);
    byte_t *d = parm_decl(L, 1);
    float *old = global_value(d);
    if (!old || !re.global_set || !remember(L, GLOBAL, d, 0, old, 0)) return answer(L, 0);
    for (int j = n; j < 4; ++j) v[j] = n == 1 && j < 3 ? v[0] : old[j];
    re.global_set(global_store(), d, v);
    return answer(L, 1);
}

static int light(lua_State *L, enum property prop, int set)
{
    const sh_script_engine *e = sh_script_api_engine();
    float old[4] = {0}, v[4] = {0};
    if (set) {
        if (prop == ON) { luaL_checktype(L, 2, LUA_TBOOLEAN); v[0] = (float)lua_toboolean(L, 2); }
        if (prop == COLOR) render_color(L, 2, v);
        if (prop == POWER || prop == RADIUS) {
            if (prop == RADIUS && lua_istable(L, 2)) sh_script_api_check_vec(L, 2, "set_radius", "radii", v);
            else v[0] = v[1] = v[2] = render_number(L, 2);
            if (v[0] < 0 || v[1] < 0 || v[2] < 0) return sh_script_refuse(L, "light values must be non-negative");
        }
    }
    byte_t *ent = sh_script_api_entity(L, 1, "light", NULL);
    if (!light_read(ent, prop, old)) return set ? answer(L, 0) : missing(L);
    if (set) {
        uint32_t id = e->spawn_id ? e->spawn_id(ent) : SH_SCRIPT_SPAWN_ID_NONE;
        return answer(L, id != SH_SCRIPT_SPAWN_ID_NONE && remember(L, prop, NULL, id, old, 0) && light_apply(ent, prop, v));
    }
    if (prop == COLOR) return vector(L, old, 4);
    if (prop == RADIUS) sh_script_api_push_vec(L, old);
    else if (prop == ON) lua_pushboolean(L, old[0] != 0);
    else lua_pushnumber(L, old[0]);
    return 1;
}

static int l_is_on(lua_State *L) { return light(L, ON, 0); }
static int l_set_on(lua_State *L) { return light(L, ON, 1); }
static int l_intensity(lua_State *L) { return light(L, POWER, 0); }
static int l_set_intensity(lua_State *L) { return light(L, POWER, 1); }
static int l_color(lua_State *L) { return light(L, COLOR, 0); }
static int l_set_color(lua_State *L) { return light(L, COLOR, 1); }
static int l_radius(lua_State *L) { return light(L, RADIUS, 0); }
static int l_set_radius(lua_State *L) { return light(L, RADIUS, 1); }

static int l_refresh_visuals(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "refresh_visuals", NULL);
    if (!ent || !re.active) return answer(L, 0);
    re.active(ent, 8);
    return answer(L, 1);
}

/* A POI element has one current target. Re-read the tracker before removing
 * anything so a later SnapMap action can take ownership of the element. */
typedef struct marker {
    uint32_t id, previous;
    int element;
    char salt[SH_SCRIPT_SALT_CAP];
} marker;
static marker *marks[5];

static byte_t *manager(void)
{
    byte_t *gm = game(), *root = gm ? AT(gm, 0x298128, byte_t *) : NULL;
    byte_t *mgr = root ? AT(root, 0x48, byte_t *) : NULL;
    return mgr && mgr[0x7b30] && AT(mgr, 0x7b38, byte_t *) ? mgr : NULL;
}

static void *tracked(byte_t *mgr, int i)
{
    return mgr && i >= 0 && i < 5 ? AT(AT(mgr, 0x7b38, byte_t *), i*0xa0+0x80, void *) : NULL;
}

static int remove_mark(marker *m, int restore)
{
    typedef void (*remove_fn)(void *, void *);
    const sh_script_engine *e = sh_script_api_engine();
    byte_t *mgr = manager();
    void *ent = e && e->resolve && m->id != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(m->id) : NULL;
    if (ent && tracked(mgr, m->element) == ent) {
        remove_fn remove = (remove_fn)SLOT(mgr, 0x12c8/8);
        if (!remove) return 0;
        remove(mgr, ent);
        if (tracked(mgr, m->element) == ent) return 0;
    }
    m->id = SH_SCRIPT_SPAWN_ID_NONE;
    if (restore && mgr && !tracked(mgr, m->element) && m->previous != SH_SCRIPT_SPAWN_ID_NONE &&
        e && e->resolve && re.poi_set) {
        void *old = e->resolve(m->previous);
        if (old) re.poi_set(mgr, &m->element, old);
    }
    return 1;
}

static int undo_mark(void *object)
{
    marker *m = object;
    int ok = remove_mark(m, 1);
    marks[m->element] = NULL;
    free(m);
    return ok;
}

static int l_poi(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "poi", NULL);
    byte_t *mgr = manager();
    for (int i = 0; ent && i < 5; ++i)
        if (tracked(mgr, i) == ent) { lua_pushinteger(L, i); return 1; }
    return missing(L);
}

static int clear_pois(lua_State *L, void *ent)
{
    int ok = 1;
    const sh_script_engine *e = sh_script_api_engine();
    for (int i = 0; i < 5; ++i) {
        marker *m = marks[i];
        if (!m || strcmp(m->salt, sh_script_salt(L))) continue;
        if (ent && (!e || !e->resolve || e->resolve(m->id) != ent)) continue;
        if (!remove_mark(m, 0)) ok = 0;
    }
    return answer(L, ok);
}

static int l_clear_pois(lua_State *L) { return clear_pois(L, NULL); }

static int l_set_poi(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ent = sh_script_api_entity(L, 1, "set_poi", NULL);
    if (!ent) return answer(L, 0);
    if (lua_isboolean(L, 2) && !lua_toboolean(L, 2)) return clear_pois(L, ent);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "element");
    lua_Integer element = luaL_optinteger(L, -1, 0);
    if (element < 0 || element >= 5) return sh_script_refuse(L, "set_poi needs an element from 0 to 4");
    int i = (int)element;
    byte_t *mgr = manager();
    if (!mgr || !re.poi_set || !e || !e->spawn_id || !e->resolve) return answer(L, 0);
    marker *m = marks[i];
    if (m && strcmp(m->salt, sh_script_salt(L))) return answer(L, 0);
    if (!m) {
        m = calloc(1, sizeof *m);
        if (!m) return answer(L, 0);
        void *old = tracked(mgr, i);
        m->element = i;
        m->previous = old ? e->spawn_id(old) : SH_SCRIPT_SPAWN_ID_NONE;
        m->id = SH_SCRIPT_SPAWN_ID_NONE;
        strcpy_s(m->salt, sizeof m->salt, sh_script_salt(L));
        if (!sh_script_teardown_track(SH_API_TEARDOWN_ENTITY, m->salt, undo_mark, m)) {
            free(m);
            return answer(L, 0);
        }
        marks[i] = m;
    }
    re.poi_set(mgr, &i, ent);
    if (tracked(mgr, i) != ent) return answer(L, 0);
    m->id = e->spawn_id(ent);
    return answer(L, 1);
}

/* Use the reviewed console dispatcher and its map restore journal. Never
 * call a Lua replacement for console.set or expose archived settings. */
static int console_call(lua_State *L, int set)
{
    const char *name = sh_script_api_check_text(L, 1, "render.cvar", "a presentation cvar", SH_SCRIPT_TEXT_ANY);
    const sh_api_cvar_policy *p = sh_policy_cvar(name);
    if (!p || p->realm != SH_API_REALM_CLIENT || p->access != SH_API_ACCESS_WRITE_RESTORE)
        return sh_script_refuse(L, "render.cvar needs a map-scoped presentation cvar");
    lua_newtable(L);
    sh_script_api_fill(L, SH_API_NS_CONSOLE);
    if (lua_getfield(L, -1, set ? "set" : "get") != LUA_TFUNCTION) return missing(L);
    lua_pushvalue(L, 1);
    if (set) lua_pushvalue(L, 2);
    lua_call(L, set + 1, 1);
    return 1;
}

static int l_cvar(lua_State *L) { return console_call(L, 0); }
static int l_set_cvar(lua_State *L) { luaL_checkany(L, 2); return console_call(L, 1); }

typedef struct debug_style {
    float color[4];
    int duration;
    unsigned char depth;
} debug_style;

static void *collector(lua_State *L, int opts, debug_style *style)
{
    typedef void *(*debug_fn)(void *);
    for (int j = 0; j < 4; ++j) style->color[j] = 1;
    render_opt_color(L, opts, style->color);
    float ms = render_float(L, opts, "duration", 0) * 1000;
    if (ms < 0 || ms >= 2147483648.f) luaL_error(L, "duration must fit a non-negative millisecond count");
    style->duration = (int)ms;
    style->depth = (unsigned char)render_flag(L, opts, "depth_test", 1);
    void *rw = world();
    debug_fn get = (debug_fn)SLOT(rw, 39);
    void *obj = get ? get(rw) : NULL;
    if (!obj) return NULL;
    /* These collectors are consumed in the stock debug pass. Request it
     * through the client presentation policy for the lifetime of this map. */
    lua_pushcfunction(L, l_set_cvar);
    lua_pushliteral(L, "r_showDebugTools");
    lua_pushboolean(L, 1);
    lua_call(L, 2, 1);
    int ok = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return ok ? obj : NULL;
}

static int l_draw_box(lua_State *L)
{
    typedef void (*box_fn)(void *, const float *, const float *, const float *, int, unsigned char);
    float bounds[6], origin[3] = {0};
    debug_style style;
    read_bounds(L, "render.draw_box", bounds);
    int opts = render_opts(L, 3);
    if (opts && lua_getfield(L, opts, "origin") != LUA_TNIL)
        sh_script_api_check_vec(L, -1, "draw_box", "origin", origin);
    void *d = collector(L, opts, &style);
    box_fn box = (box_fn)SLOT(d, 22);
    if (!box) return answer(L, 0);
    box(d, style.color, bounds, origin, style.duration, style.depth);
    return answer(L, 1);
}

static int l_draw_polygon(lua_State *L)
{
    /* Slot 21 copies the count and the array of idVec5s synchronously. */
    struct winding { void *vt; int count, pad; float (*points)[5]; int capacity; } w = {0};
    typedef void (*poly_fn)(void *, const float *, const struct winding *, int, unsigned char);
    debug_style style;
    luaL_checktype(L, 1, LUA_TTABLE);
    int opts = render_opts(L, 2);
    size_t n = lua_rawlen(L, 1);
    if (n < 3 || n > INT_MAX / sizeof *w.points) return sh_script_refuse(L, "a polygon needs at least three vertices");
    w.count = w.capacity = (int)n;
    w.points = lua_newuserdatauv(L, n * sizeof *w.points, 0);
    for (int i = 0; i < w.count; ++i) {
        lua_rawgeti(L, 1, i+1);
        sh_script_api_check_vec(L, -1, "draw_polygon", "a vertex", w.points[i]);
        w.points[i][3] = w.points[i][4] = 0;
        lua_pop(L, 1);
    }
    void *d = collector(L, opts, &style);
    poly_fn draw = (poly_fn)SLOT(d, 21);
    if (!draw) return answer(L, 0);
    draw(d, style.color, &w, style.duration, style.depth);
    return answer(L, 1);
}

static int l_draw_text(lua_State *L)
{
    typedef void (*text_fn)(void *, const char *, const float *, float, float, const float *,
                            unsigned char, int, unsigned char, unsigned char);
    typedef void (*axis_fn)(void *, const char *, const float *, float, const float *, const float *,
                            unsigned char, int, unsigned char, unsigned char);
    const char *s = sh_script_api_check_text(L, 1, "draw_text", "text", 127);
    float pos[3], axis[9];
    debug_style style;
    sh_script_api_check_vec(L, 2, "draw_text", "position", pos);
    int opts = render_opts(L, 3);
    float scale = render_float(L, opts, "scale", 1), angle = render_float(L, opts, "angle", 0);
    int align = (int)render_flag(L, opts, "center", 0), bold = render_flag(L, opts, "bold", 0);
    int oriented = opts && lua_getfield(L, opts, "axis") != LUA_TNIL;
    if (oriented) {
        luaL_checktype(L, -1, LUA_TTABLE);
        for (int j = 0; j < 3; ++j) {
            lua_rawgeti(L, -1, j+1);
            sh_script_api_check_vec(L, -1, "draw_text", "an axis vector", axis + 3*j);
            lua_pop(L, 1);
        }
    }
    void *d = collector(L, opts, &style);
    if (oriented && SLOT(d, 25))
        ((axis_fn)SLOT(d, 25))(d, s, pos, scale, style.color, axis, (unsigned char)align, style.duration, style.depth, (unsigned char)bold);
    else if (!oriented && SLOT(d, 23))
        ((text_fn)SLOT(d, 23))(d, s, pos, scale, angle, style.color, (unsigned char)align, style.duration, style.depth, (unsigned char)bold);
    else return answer(L, 0);
    return answer(L, 1);
}

#include "script_api_render_world.gen.h"

void sh_render_register(const sh_render_engine *engine)
{
    re = *engine;
    sh_script_api_add_rows(k_api_render_world, K_API_RENDER_WORLD_COUNT);
}

#ifndef SH_SCRIPT_PURE
#include "../../../engine_build.h"
#include "../../../entity.h"
#include "../../../signatures.h"

void *sh_script_decl_list(const char *type, void **registry);

void sh_render_install(const uint8_t *base)
{
    sh_render_engine e = {0};
    sig_result r;
    unsigned store = SH_RVA(0x6fd5fb8, 0x58e07b8);
    e.game = sh_entity_gamemgr;
    e.area_offset = SH_RVA(0x852c0, 0x85280);
    e.decl_list = sh_script_decl_list;
    if (store) e.store = (byte_t ***)(base + store);
#define RESOLVE(field, name) if (sh_sig_resolve_id(base, SH_SIG_##name, &r) == SIG_OK) e.field = (void *)r.addr
    RESOLVE(global_set, RenderGlobalSet);
    RESOLVE(active, EntityBecomeActive);
    RESOLVE(snap_on, RenderLightOn);
    RESOLVE(snap_intensity, RenderLightIntensity);
    RESOLVE(light_enable, RenderLightEnable);
    RESOLVE(light_disable, RenderLightDisable);
    RESOLVE(light_power, RenderLightPower);
    RESOLVE(poi_set, RenderPoiSet);
#undef RESOLVE
    sh_render_register(&e);
}
#endif
