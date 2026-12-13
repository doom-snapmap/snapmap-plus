/* Read the AAS2 selected by this actor. Area zero is the solid leaf,
 * and the executable's floor traces abort the map on an unloaded file. */
#include "script_api_ai_internal.h"
#include "../../script_api_common.h"
#include <math.h>
#include <limits.h>
#include <string.h>

typedef struct {
    float fraction, end[3];
    int last;
    struct { int area, edge; float point[3]; } first_edge, last_edge;
    int max_areas, nareas, max_reaches, nreaches;
    int *areas, *reaches;
} floor_trace;
C_ASSERT(sizeof(floor_trace) == 96 && offsetof(floor_trace, areas) == 80);

typedef struct { unsigned travel; unsigned short flags; short cluster; float lo[3], hi[3], center[3]; } area_info;
typedef struct {
    void *store;
    const uint8_t *file;
    int count, tree;
    unsigned travel, exclude;
    unsigned short flags;
} navigation;

typedef void *(*store_fn)(void *);
typedef int (*count_fn)(void *);
typedef const uint8_t *(*record_fn)(void *, int);
typedef unsigned short (*flags_fn)(void *, int);
typedef int (*point_fn)(void *, int, const float *, unsigned short, unsigned);
typedef int (*route_fn)(void *, int, const float *, int, const float *, unsigned, unsigned short, int,
                        int *, int *, uint8_t, int *);
typedef uint8_t (*floor_fn)(void *, floor_trace *, const float *, int, const float *, int, unsigned,
                            uint8_t, uint8_t, uint8_t);
typedef uint8_t (*point_trace_fn)(void *, floor_trace *, const float *, int, const float *, unsigned,
                                  uint8_t, uint8_t, uint8_t);
typedef float (*fraction_fn)(void *, const float *, int, const float *, unsigned);

#define SLOT(obj, index, type) ((type)sh_ai_vfn((obj), (index) * sizeof(void *)))

static int nothing(lua_State *L) { lua_pushnil(L); return 1; }

static lua_Integer option(lua_State *L, int opts, const char *name, lua_Integer fallback, lua_Integer max)
{
    lua_Integer v;
    if (!opts || lua_isnoneornil(L, opts)) return fallback;
    luaL_checktype(L, opts, LUA_TTABLE);
    lua_getfield(L, opts, name);
    v = lua_isnil(L, -1) ? fallback : luaL_checkinteger(L, -1);
    if (v < 0 || v > max) return luaL_error(L, "navigation option '%s' is out of range", name);
    lua_pop(L, 1);
    return v;
}

static void integer(lua_State *L, const char *name, lua_Integer v)
{
    lua_pushinteger(L, v);
    lua_setfield(L, -2, name);
}

static void vector(lua_State *L, const char *name, const float v[3])
{
    sh_script_api_push_vec(L, v);
    lua_setfield(L, -2, name);
}

static int valid(const navigation *n, int id) { return id > 0 && id < n->count; }

static int open_nav(lua_State *L, const char *call, int opts, navigation *n, float *start)
{
    const sh_script_engine *e = sh_script_api_engine();
    lua_Integer travel = option(L, opts, "travel_flags", 0, UINT_MAX);
    int custom = 0, from = 0;
    void *actor;
    store_fn store;
    count_fn count;
    n->tree = (int)option(L, opts, "tree", 0, INT_MAX);
    n->flags = (unsigned short)option(L, opts, "area_flags", 0xffff, 0xffff);
    n->exclude = (unsigned)option(L, opts, "exclude_travel", 0, UINT_MAX);
    if (opts && lua_istable(L, opts)) {
        lua_getfield(L, opts, "travel_flags");
        custom = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (start) {
            lua_getfield(L, opts, "from");
            if (!lua_isnil(L, -1)) {
                if (!sh_script_api_check_point(L, lua_gettop(L), call, "from", start)) return 0;
                from = 1;
            }
            lua_pop(L, 1);
        }
    }
    actor = sh_script_api_entity(L, 1, call, NULL);
    if (!actor || sh_script_api_kind(actor) != SH_SCRIPT_KIND_AI || !(store = SLOT(actor, 229, store_fn))) return 0;
    if (start && !from && (!e || !e->origin || !e->origin(actor, start))) return 0;
    __try {
        n->store = store(actor);
        if (!n->store || !(n->file = ((const uint8_t **)n->store)[1])) return 0;
        if (!*(void *const *)(n->file + 0x2c8) || !*(void *const *)(n->file + 0x238) ||
            n->tree >= *(const int *)(n->file + 0x240)) return 0;
        count = SLOT(n->store, 51, count_fn);
        if (!count) return 0;
        n->count = count(n->store);
        n->travel = custom ? (unsigned)travel : *(unsigned *)((uint8_t *)actor + 0xdfd0);
        return n->count > 1 && n->count == *(const int *)(n->file + 0x2d0);
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
}

/* The wrapper takes the BSP tree first, then the position and two masks.
 * The area mask is inclusive and the travel mask here is exclusive. */
static int locate(const navigation *n, const float p[3])
{
    point_fn point = SLOT(n->store, 11, point_fn);
    int id;
    if (!point || !isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) return 0;
    __try { id = point(n->store, n->tree, p, n->flags, n->exclude); }
    __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
    return valid(n, id) ? id : 0;
}

static int area(const navigation *n, int id, area_info *a)
{
    record_fn record = SLOT(n->store, 54, record_fn), bounds = SLOT(n->store, 29, record_fn);
    flags_fn flags = SLOT(n->store, 32, flags_fn);
    count_fn size = SLOT(n->store, 28, count_fn);
    const uint8_t *r;
    const short *b;
    int i;
    if (!valid(n, id) || !record || !flags || !bounds || !size) return 0;
    __try {
        if (id >= size(n->store) || !*(void *const *)(n->file + 0x448)) return 0;
        r = record(n->store, id);
        b = (const short *)bounds(n->store, id);
        if (!r || !b) return 0;
        a->travel = *(const unsigned *)r;
        a->flags = flags(n->store, id);
        a->cluster = *(const short *)(r + 12);
        for (i = 0; i < 3; i++) {
            a->lo[i] = b[i];
            a->hi[i] = b[i + 3];
            a->center[i] = (a->lo[i] + a->hi[i]) * 0.5f;
        }
        return 1;
    } __except (sh_ai_av_only(GetExceptionCode())) { return 0; }
}

static int push_area(lua_State *L, int id, const area_info *a)
{
    lua_createtable(L, 0, 6);
    integer(L, "number", id);
    integer(L, "flags", a->flags);
    integer(L, "travel_flags", a->travel);
    integer(L, "cluster", a->cluster);
    vector(L, "center", a->center);
    lua_createtable(L, 0, 2);
    vector(L, "min", a->lo);
    vector(L, "max", a->hi);
    lua_setfield(L, -2, "bounds");
    return 1;
}

static int l_nav_area(lua_State *L)
{
    navigation n;
    area_info a;
    float p[3];
    int id, given = !lua_isnoneornil(L, 2);
    if (given && !sh_script_api_check_point(L, 2, "nav_area", "position", p)) return nothing(L);
    if (!open_nav(L, "nav_area", 3, &n, given ? NULL : p)) return nothing(L);
    id = locate(&n, p);
    return area(&n, id, &a) ? push_area(L, id, &a) : nothing(L);
}

static int l_nav_areas(lua_State *L)
{
    navigation n;
    area_info a;
    int i, k = 0, limit = (int)option(L, 2, "limit", INT_MAX, INT_MAX);
    int first = (int)option(L, 2, "first", 1, INT_MAX);
    unsigned require = (unsigned)option(L, 2, "require_travel", 0, UINT_MAX);
    if (!open_nav(L, "nav_areas", 2, &n, NULL)) return nothing(L);
    lua_newtable(L);
    for (i = first > 0 ? first : 1; i < n.count && k < limit; ++i) {
        if (!area(&n, i, &a)) return nothing(L);
        if ((n.flags != 0xffff && !(a.flags & n.flags)) || (a.travel & n.exclude) ||
            (a.travel & require) != require) continue;
        push_area(L, i, &a);
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

static int l_nav_route(lua_State *L)
{
    navigation n;
    float start[3], goal[3], next[3];
    int src, dst, status, time = 0, reach = -1, next_id = 0;
    int user = (int)option(L, 3, "user", 65535, 65535);
    int flags = (int)option(L, 3, "route_flags", 0, INT_MAX);
    int budget = (int)option(L, 3, "budget", 0, INT_MAX);
    lua_Integer number = lua_isinteger(L, 2) ? lua_tointeger(L, 2) : 0;
    route_fn route;
    area_info a;
    if (!lua_isinteger(L, 2) && !sh_script_api_check_point(L, 2, "nav_route", "goal", goal)) return nothing(L);
    if (!open_nav(L, "nav_route", 3, &n, start) || !(src = locate(&n, start))) return nothing(L);
    if (lua_isinteger(L, 2)) {
        if (number < 1 || number >= n.count || !area(&n, (int)number, &a)) return nothing(L);
        dst = (int)number;
        memcpy(goal, a.center, sizeof goal);
    } else if (!(dst = locate(&n, goal))) return nothing(L);
    route = SLOT(n.store, 39, route_fn);
    if (!route) return nothing(L);
    __try {
        status = route(n.store, src, start, dst, goal, n.travel, (unsigned short)user, flags,
                       &time, &reach, budget > 0, &budget);
        if (!status && src == dst) {
            next_id = dst;
            memcpy(next, goal, sizeof next);
        } else if (!status && reach >= 0 && reach < *(const int *)(n.file + 0x2b8)) {
            record_fn get = SLOT(n.store, 56, record_fn);
            const uint8_t *r = get ? get(n.store, reach) : NULL;
            if (r) {
                next_id = *(const unsigned short *)(r + 8);
                for (int j = 0; j < 3; ++j) next[j] = ((const short *)(r + 12))[j];
            }
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { return nothing(L); }
    lua_createtable(L, 0, 6);
    lua_pushboolean(L, status == 0);
    lua_setfield(L, -2, "reachable");
    integer(L, "status", status);
    integer(L, "area", dst);
    if (!status) integer(L, "travel_time", time);
    if (valid(&n, next_id)) {
        integer(L, "next_area", next_id);
        vector(L, "point", next);
    }
    return 1;
}

static int trace_floor(lua_State *L, const char *call, int slot)
{
    navigation n;
    floor_trace t = {0};
    float start[3], end[3], fraction;
    int src, dst, ok;
    int explicit_area = slot == 22 && lua_isinteger(L, 3);
    int opts = explicit_area || (slot == 22 && lua_isnil(L, 3)) ? 4 : 3;
    lua_Integer goal = explicit_area ? lua_tointeger(L, 3) : 0;
    int same_up = 0, flat = 0, clip = 1;
    if (!sh_script_api_check_point(L, 2, call, "destination", end)) return nothing(L);
    if (slot != 24 && lua_istable(L, opts)) {
        lua_getfield(L, opts, "same_up"); same_up = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, opts, "flat"); flat = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, opts, "clip"); clip = lua_isnil(L, -1) || lua_toboolean(L, -1); lua_pop(L, 1);
    }
    if (!open_nav(L, call, opts, &n, start)) return nothing(L);
    /* The native function leaves XMM0 unset on a line with no XY extent. */
    if (slot == 24 && start[0] == end[0] && start[1] == end[1]) {
        lua_pushnumber(L, 1.0);
        return 1;
    }
    if (!(src = locate(&n, start))) return nothing(L);
    if (explicit_area && (goal < 1 || goal >= n.count)) return nothing(L);
    dst = slot == 22 ? (explicit_area ? (int)goal : locate(&n, end)) : 0;
    if (slot == 22 && !dst) return nothing(L);
    __try {
        if (slot == 24) {
            fraction_fn f = SLOT(n.store, 24, fraction_fn);
            if (!f) return nothing(L);
            fraction = f(n.store, start, src, end, n.travel);
            ok = 1;
        } else if (slot == 22) {
            floor_fn f = SLOT(n.store, 22, floor_fn);
            ok = f && f(n.store, &t, start, src, end, dst, n.travel, (uint8_t)same_up, (uint8_t)flat, (uint8_t)clip);
            fraction = t.fraction;
        } else {
            point_trace_fn f = SLOT(n.store, 23, point_trace_fn);
            ok = f && f(n.store, &t, start, src, end, n.travel, (uint8_t)same_up, (uint8_t)flat, (uint8_t)clip);
            fraction = t.fraction;
        }
    } __except (sh_ai_av_only(GetExceptionCode())) { return nothing(L); }
    if (!ok || !isfinite(fraction)) return nothing(L);
    if (slot == 24) { lua_pushnumber(L, fraction); return 1; }
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, fraction); lua_setfield(L, -2, "fraction");
    vector(L, "position", t.end);
    integer(L, "area", t.last);
    lua_pushboolean(L, slot == 22 ? src == dst || t.last == dst || (clip && fraction == 1) : fraction >= 1);
    lua_setfield(L, -2, "reached");
    return 1;
}

static int l_nav_trace_to_area(lua_State *L) { return trace_floor(L, "nav_trace_to_area", 22); }
static int l_nav_trace(lua_State *L) { return trace_floor(L, "nav_trace", 23); }
static int l_nav_trace_fraction(lua_State *L) { return trace_floor(L, "nav_trace_fraction", 24); }

#include "script_api_ai_nav.gen.h"

int sh_ai_nav_register(void)
{
    return sh_script_api_add_rows(k_api_ai_nav, K_API_AI_NAV_COUNT);
}
