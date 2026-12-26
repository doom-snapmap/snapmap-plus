/* World queries and the physics namespace. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_api_common.h"
#include "physics.h"
#include "masks.h"
#ifdef SH_SCRIPT_PURE
const ph_engine *ph_host;
#else
const ph_engine *ph_host = &ph_native;
#endif
#ifdef SH_DIAG
#include "../../../diag_status.h"
#endif

#define TRACE_RIM           8          /* rays around the centre line of a thick trace */
#define PI                  3.14159265358979323846
#define OVERLAP_RAW_MAX     1024       /* max clip models fetched from idClip::ClipModelsTouchingBounds */
#define OVERLAP_DEFAULT_MAX 256        /* default max entities returned when opts.max_results is omitted */
#define OVERLAP_IGNORE_MAX  64         /* max ignored entities in opts.ignore */
#define OVERLAP_ALL_MASK    0xFFFFFFFFu

typedef struct near_hit { void *ent; double d2; } near_hit;

typedef struct query_opts {
    uint32_t content_mask;
    int      max_results;
    uint32_t ignore[OVERLAP_IGNORE_MAX];
    int      nignore;
} query_opts;

typedef struct sphere_hit {
    uint32_t spawn_id;
    void    *ent;
    double   d2;
} sphere_hit;

typedef struct capsule_hit {
    uint32_t spawn_id;
    void    *ent;
    double   fraction;
    double   d2;
    float    point[3];
} capsule_hit;

static int near_cmp(const void *a, const void *b)
{
    double x = ((const near_hit *)a)->d2, y = ((const near_hit *)b)->d2;
    return x < y ? -1 : x > y ? 1 : 0;
}

static int sphere_cmp(const void *a, const void *b)
{
    const sphere_hit *x = (const sphere_hit *)a, *y = (const sphere_hit *)b;
    return x->d2 < y->d2 ? -1 : x->d2 > y->d2 ? 1 : 0;
}

static int capsule_cmp(const void *a, const void *b)
{
    const capsule_hit *x = (const capsule_hit *)a, *y = (const capsule_hit *)b;
    if (x->fraction < y->fraction) return -1;
    if (x->fraction > y->fraction) return 1;
    return x->d2 < y->d2 ? -1 : x->d2 > y->d2 ? 1 : 0;
}

static int ignored_id(const query_opts *o, uint32_t sid)
{
    int i;
    for (i = 0; i < o->nignore; i++) if (o->ignore[i] == sid) return 1;
    return 0;
}

static void parse_query_opts(lua_State *L, int idx, const char *call, const sh_script_engine *e, query_opts *out)
{
    ph_options(L,idx,call,"content_mask ignore max_results");
    out->content_mask = OVERLAP_ALL_MASK;
    out->max_results = OVERLAP_DEFAULT_MAX;
    out->nignore = 0;
    if (lua_isnoneornil(L, idx)) return;
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs options as a table, got %s", call, luaL_typename(L, idx));
    lua_getfield(L, idx, "content_mask");
    if (!lua_isnil(L, -1)) {
        out->content_mask = ph_mask(L,-1,call);
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "max_results");
    if (!lua_isnil(L, -1)) {
        double v = sh_script_api_check_number(L, -1, call, "max_results");
        if (!(v >= 1.0) || v != floor(v))
            sh_script_refuse(L, "\"%s\" needs max_results of at least 1, got %g", call, v);
        out->max_results = v > (double)OVERLAP_RAW_MAX ? OVERLAP_RAW_MAX : (int)v;
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "ignore");
    if (!lua_isnil(L, -1)) {
        if (luaL_testudata(L, -1, "entity")) {
            void *ent = sh_script_api_entity(L, -1, call, NULL);
            if (ent && e && e->spawn_id) {
                uint32_t sid = e->spawn_id(ent);
                if (sid != SH_SCRIPT_SPAWN_ID_NONE && sid != SH_SCRIPT_SPAWN_ID_WORLD)
                    out->ignore[out->nignore++] = sid;
            }
        } else if (lua_type(L, -1) == LUA_TTABLE) {
            size_t len = lua_rawlen(L, -1), i;
            for (i = 1; i <= len; i++) {
                void *ent;
                lua_rawgeti(L, -1, (lua_Integer)i);
                if (!luaL_testudata(L, -1, "entity"))
                    sh_script_refuse(L, "\"%s\" needs ignore to hold entities, got %s at index %u",
                                     call, luaL_typename(L, -1), (unsigned)i);
                ent = sh_script_api_entity(L, -1, call, NULL);
                lua_pop(L, 1);
                if (ent && e && e->spawn_id) {
                    uint32_t sid = e->spawn_id(ent);
                    if (sid != SH_SCRIPT_SPAWN_ID_NONE && sid != SH_SCRIPT_SPAWN_ID_WORLD && !ignored_id(out, sid)) {
                        if (out->nignore == OVERLAP_IGNORE_MAX)
                            sh_script_refuse(L, "\"%s\" takes up to %d ignored entities", call, OVERLAP_IGNORE_MAX);
                        out->ignore[out->nignore++] = sid;
                    }
                }
            }
        } else {
            sh_script_refuse(L, "\"%s\" needs ignore as an entity or a list of entities, got %s",
                             call, luaL_typename(L, -1));
        }
    }
    lua_pop(L, 1);
}

static int bounds_valid(const float bmin[3], const float bmax[3])
{
    int k;
    for (k = 0; k < 3; k++) {
        if (!isfinite(bmin[k]) || !isfinite(bmax[k]) || bmin[k] > bmax[k]) return 0;
    }
    return 1;
}

static double point_aabb_dist2(const float p[3], const float bmin[3], const float bmax[3], float closest[3])
{
    double d2 = 0.0;
    int k;
    for (k = 0; k < 3; k++) {
        double v = p[k], lo = bmin[k], hi = bmax[k];
        double c = v < lo ? lo : (v > hi ? hi : v);
        double d = v - c;
        if (closest) closest[k] = (float)c;
        d2 += d * d;
    }
    return d2;
}

/* Exact minimum squared distance and earliest projection fraction t in [0, 1] between segment [a, b] and AABB. */
static double segment_aabb_dist2(const float a[3], const float b[3], const float bmin[3], const float bmax[3],
                                 double *out_t, float out_point[3])
{
    double d[3], dlen2, t0 = 0.0, t1 = 1.0;
    double pts[8];
    int m = 0, k, i, j;
    double best_d2, best_t;
    float best_pt[3];

    for (k = 0; k < 3; k++) d[k] = (double)b[k] - (double)a[k];
    dlen2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    if (dlen2 <= 1e-12) {
        *out_t = 0.0;
        return point_aabb_dist2(a, bmin, bmax, out_point);
    }

    /* Fast exact slab intersection test: if segment enters AABB, earliest contact has distance 0. */
    for (k = 0; k < 3; k++) {
        if (fabs(d[k]) <= 1e-12) {
            if (a[k] < bmin[k] || a[k] > bmax[k]) { t0 = 2.0; t1 = -1.0; break; }
        } else {
            double s0 = ((double)bmin[k] - a[k]) / d[k];
            double s1 = ((double)bmax[k] - a[k]) / d[k];
            if (s0 > s1) { double tmp = s0; s0 = s1; s1 = tmp; }
            if (s0 > t0) t0 = s0;
            if (s1 < t1) t1 = s1;
        }
    }
    if (t0 <= t1 && t1 >= 0.0 && t0 <= 1.0) {
        double t = t0 < 0.0 ? 0.0 : (t0 > 1.0 ? 1.0 : t0);
        *out_t = t;
        for (k = 0; k < 3; k++) out_point[k] = (float)(a[k] + t * d[k]);
        return 0.0;
    }

    /* Piecewise-quadratic convex minimization over slab breakpoints in [0, 1]. */
    pts[m++] = 0.0;
    pts[m++] = 1.0;
    for (k = 0; k < 3; k++) {
        if (fabs(d[k]) > 1e-12) {
            double s0 = ((double)bmin[k] - a[k]) / d[k];
            double s1 = ((double)bmax[k] - a[k]) / d[k];
            if (s0 > 0.0 && s0 < 1.0) pts[m++] = s0;
            if (s1 > 0.0 && s1 < 1.0) pts[m++] = s1;
        }
    }
    for (i = 1; i < m; i++) {
        double v = pts[i];
        for (j = i; j > 0 && pts[j - 1] > v; j--) pts[j] = pts[j - 1];
        pts[j] = v;
    }

    best_t = 0.0;
    best_d2 = point_aabb_dist2(a, bmin, bmax, best_pt);

    for (i = 0; i + 1 < m; i++) {
        double lo = pts[i], hi = pts[i + 1], mid, num = 0.0, den = 0.0;
        float p_cand[3], c_cand[3];
        double cand_d2;
        if (hi - lo > 1e-12) {
            mid = 0.5 * (lo + hi);
            for (k = 0; k < 3; k++) {
                double pk = a[k] + mid * d[k];
                if (pk < bmin[k]) {
                    num += ((double)bmin[k] - a[k]) * d[k];
                    den += d[k] * d[k];
                } else if (pk > bmax[k]) {
                    num += ((double)bmax[k] - a[k]) * d[k];
                    den += d[k] * d[k];
                }
            }
            if (den > 1e-18) {
                double t_star = num / den;
                if (t_star < lo) t_star = lo;
                if (t_star > hi) t_star = hi;
                for (k = 0; k < 3; k++) p_cand[k] = (float)(a[k] + t_star * d[k]);
                cand_d2 = point_aabb_dist2(p_cand, bmin, bmax, c_cand);
                if (cand_d2 + 1e-9 < best_d2 || (fabs(cand_d2 - best_d2) <= 1e-9 && t_star < best_t)) {
                    best_d2 = cand_d2; best_t = t_star; memcpy(best_pt, c_cand, sizeof best_pt);
                }
            }
        }
        for (k = 0; k < 3; k++) p_cand[k] = (float)(a[k] + hi * d[k]);
        cand_d2 = point_aabb_dist2(p_cand, bmin, bmax, c_cand);
        if (cand_d2 + 1e-9 < best_d2 || (fabs(cand_d2 - best_d2) <= 1e-9 && hi < best_t)) {
            best_d2 = cand_d2; best_t = hi; memcpy(best_pt, c_cand, sizeof best_pt);
        }
    }

    *out_t = best_t;
    memcpy(out_point, best_pt, sizeof best_pt);
    return best_d2;
}

static int l_overlap_box(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float center[3], half[3], mins[3], maxs[3];
    query_opts opts;
    sh_script_bounds_hit *raw;
    uint32_t *seen;
    int have, nraw, nseen = 0, out_n = 0, i, j;
    have = sh_script_api_check_point(L, 1, "overlap_box", "the center", center);
    sh_script_api_check_vec(L, 2, "overlap_box", "the half extents", half);
    if (!(half[0] >= 0.0f && half[1] >= 0.0f && half[2] >= 0.0f))
        sh_script_refuse(L, "\"overlap_box\" needs half extents of 0 or more on x, y and z");
    parse_query_opts(L, 3, "overlap_box", e, &opts);
    lua_newtable(L);
    if (!have || !e || !e->touching_bounds || !e->resolve) return 1;
    for (i = 0; i < 3; i++) {
        mins[i] = center[i] - half[i];
        maxs[i] = center[i] + half[i];
    }
    raw = (sh_script_bounds_hit *)lua_newuserdatauv(L, (size_t)OVERLAP_RAW_MAX * sizeof *raw, 0);
    seen = (uint32_t *)lua_newuserdatauv(L, (size_t)OVERLAP_RAW_MAX * sizeof *seen, 0);
    nraw = e->touching_bounds(mins, maxs, opts.content_mask, raw, OVERLAP_RAW_MAX);
    for (i = 0; i < nraw && out_n < opts.max_results; i++) {
        uint32_t sid = raw[i].spawn_id;
        void *ent;
        sh_script_handle h;
        int dup = 0;
        if (sid == SH_SCRIPT_SPAWN_ID_NONE || sid == SH_SCRIPT_SPAWN_ID_WORLD || ignored_id(&opts, sid)) continue;
        for (j = 0; j < nseen; j++) if (seen[j] == sid) { dup = 1; break; }
        if (dup) continue;
        seen[nseen++] = sid;
        ent = e->resolve(sid);
        if (!ent) continue;
        h = sh_script_api_handle_of(ent);
        if (!h) continue;
        sh_script_push_entity(L, h);
        lua_rawseti(L, -4, ++out_n);
    }
    lua_pop(L, 2);
    return 1;
}

static int l_overlap_sphere(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float center[3], mins[3], maxs[3];
    double radius, r2;
    query_opts opts;
    sh_script_bounds_hit *raw;
    sphere_hit *hits;
    int have, nraw, nhits = 0, out_n = 0, i, j;
    have = sh_script_api_check_point(L, 1, "overlap_sphere", "the center", center);
    radius = sh_script_api_check_number(L, 2, "overlap_sphere", "the radius");
    if (!(radius >= 0.0))
        sh_script_refuse(L, "\"overlap_sphere\" needs a radius of 0 or more, got %g", radius);
    parse_query_opts(L, 3, "overlap_sphere", e, &opts);
    lua_newtable(L);
    if (!have || !e || !e->touching_bounds || !e->resolve) return 1;
    r2 = radius * radius;
    for (i = 0; i < 3; i++) {
        mins[i] = center[i] - (float)radius;
        maxs[i] = center[i] + (float)radius;
    }
    raw = (sh_script_bounds_hit *)lua_newuserdatauv(L, (size_t)OVERLAP_RAW_MAX * sizeof *raw, 0);
    hits = (sphere_hit *)lua_newuserdatauv(L, (size_t)OVERLAP_RAW_MAX * sizeof *hits, 0);
    nraw = e->touching_bounds(mins, maxs, opts.content_mask, raw, OVERLAP_RAW_MAX);
    for (i = 0; i < nraw; i++) {
        uint32_t sid = raw[i].spawn_id;
        void *ent;
        double d2;
        float o[3];
        if (sid == SH_SCRIPT_SPAWN_ID_NONE || sid == SH_SCRIPT_SPAWN_ID_WORLD || ignored_id(&opts, sid)) continue;
        ent = e->resolve(sid);
        if (!ent) continue;
        if (bounds_valid(raw[i].mins, raw[i].maxs)) {
            d2 = point_aabb_dist2(center, raw[i].mins, raw[i].maxs, NULL);
        } else if (e->origin && e->origin(ent, o)) {
            d2 = point_aabb_dist2(center, o, o, NULL);
        } else {
            continue;
        }
        if (d2 > r2 + 1e-6) continue;
        for (j = 0; j < nhits; j++) {
            if (hits[j].spawn_id == sid) {
                if (d2 < hits[j].d2) hits[j].d2 = d2;
                break;
            }
        }
        if (j == nhits) {
            hits[nhits].spawn_id = sid;
            hits[nhits].ent = ent;
            hits[nhits].d2 = d2;
            nhits++;
        }
    }
    if (nhits > 1) qsort(hits, (size_t)nhits, sizeof hits[0], sphere_cmp);
    for (i = 0; i < nhits && out_n < opts.max_results; i++) {
        sh_script_handle h = sh_script_api_handle_of(hits[i].ent);
        if (!h) continue;
        sh_script_push_entity(L, h);
        lua_rawseti(L, -4, ++out_n);
    }
    lua_pop(L, 2);
    return 1;
}

static int l_sweep_capsule(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float start_pos[3], end_pos[3], mins[3], maxs[3];
    double radius, r2;
    query_opts opts;
    sh_script_bounds_hit *raw;
    capsule_hit *hits;
    int have_start, have_end, nraw, nhits = 0, out_n = 0, i, j;
    have_start = sh_script_api_check_point(L, 1, "sweep_capsule", "where the sweep starts", start_pos);
    have_end = sh_script_api_check_point(L, 2, "sweep_capsule", "where the sweep ends", end_pos);
    radius = sh_script_api_check_number(L, 3, "sweep_capsule", "the radius");
    if (!(radius >= 0.0))
        sh_script_refuse(L, "\"sweep_capsule\" needs a radius of 0 or more, got %g", radius);
    parse_query_opts(L, 4, "sweep_capsule", e, &opts);
    lua_newtable(L);
    if (!have_start || !have_end || !e || !e->touching_bounds || !e->resolve) return 1;
    r2 = radius * radius;
    for (i = 0; i < 3; i++) {
        float lo = start_pos[i] < end_pos[i] ? start_pos[i] : end_pos[i];
        float hi = start_pos[i] > end_pos[i] ? start_pos[i] : end_pos[i];
        mins[i] = lo - (float)radius;
        maxs[i] = hi + (float)radius;
    }
    raw = (sh_script_bounds_hit *)lua_newuserdatauv(L, (size_t)OVERLAP_RAW_MAX * sizeof *raw, 0);
    hits = (capsule_hit *)lua_newuserdatauv(L, (size_t)OVERLAP_RAW_MAX * sizeof *hits, 0);
    nraw = e->touching_bounds(mins, maxs, opts.content_mask, raw, OVERLAP_RAW_MAX);
    for (i = 0; i < nraw; i++) {
        uint32_t sid = raw[i].spawn_id;
        void *ent;
        double t = 0.0, d2;
        float pt[3], o[3];
        if (sid == SH_SCRIPT_SPAWN_ID_NONE || sid == SH_SCRIPT_SPAWN_ID_WORLD || ignored_id(&opts, sid)) continue;
        ent = e->resolve(sid);
        if (!ent) continue;
        if (bounds_valid(raw[i].mins, raw[i].maxs)) {
            d2 = segment_aabb_dist2(start_pos, end_pos, raw[i].mins, raw[i].maxs, &t, pt);
        } else if (e->origin && e->origin(ent, o)) {
            d2 = segment_aabb_dist2(start_pos, end_pos, o, o, &t, pt);
        } else {
            continue;
        }
        if (d2 > r2 + 1e-6) continue;
        for (j = 0; j < nhits; j++) {
            if (hits[j].spawn_id == sid) {
                if (t < hits[j].fraction - 1e-9 || (fabs(t - hits[j].fraction) <= 1e-9 && d2 < hits[j].d2)) {
                    hits[j].fraction = t;
                    hits[j].d2 = d2;
                    memcpy(hits[j].point, pt, sizeof pt);
                }
                break;
            }
        }
        if (j == nhits) {
            hits[nhits].spawn_id = sid;
            hits[nhits].ent = ent;
            hits[nhits].fraction = t;
            hits[nhits].d2 = d2;
            memcpy(hits[nhits].point, pt, sizeof pt);
            nhits++;
        }
    }
    if (nhits > 1) qsort(hits, (size_t)nhits, sizeof hits[0], capsule_cmp);
    for (i = 0; i < nhits && out_n < opts.max_results; i++) {
        sh_script_handle h = sh_script_api_handle_of(hits[i].ent);
        if (!h) continue;
        lua_createtable(L, 0, 4);
        sh_script_push_entity(L, h);              lua_setfield(L, -2, "entity");
        lua_pushnumber(L, hits[i].fraction);      lua_setfield(L, -2, "fraction");
        sh_script_api_push_vec(L, hits[i].point); lua_setfield(L, -2, "point");
        lua_pushnumber(L, sqrt(hits[i].d2));      lua_setfield(L, -2, "distance");
        lua_rawseti(L, -4, ++out_n);
    }
    lua_pop(L, 2);
    return 1;
}

static int l_entities_near(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float c[3], o[3];
    double r = 0, r2;
    near_hit *hits = NULL, *grown;
    int n = 0, cap = 0, num, slots, i, buf;
    int have = sh_script_api_check_point(L, 1, "entities_near", "the center", c);
    r = sh_script_api_check_number(L, 2, "entities_near", "the radius");
    if (!(r >= 0))
        sh_script_refuse(L, "\"entities_near\" needs a radius of 0 or more, got %g", r);
    lua_pushnil(L);                         /* the hits, as a userdata the collector frees on any exit */
    buf = lua_gettop(L);
    lua_newtable(L);
    if (!have || !e || !e->slots || !e->slot_spawn_id || !e->resolve || !e->origin) return 1;
    r2 = r * r;
    slots = e->slots();
    for (num = 0; num < slots; num++) {
        uint32_t id = e->slot_spawn_id(num);
        void *ent;
        double dx, dy, dz, d2;
        if (id == SH_SCRIPT_SPAWN_ID_NONE || id == SH_SCRIPT_SPAWN_ID_WORLD) continue;
        ent = e->resolve(id);
        if (!ent || !e->origin(ent, o)) continue;
        dx = (double)o[0] - c[0]; dy = (double)o[1] - c[1]; dz = (double)o[2] - c[2];
        d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > r2) continue;
        if (n == cap) {                     /* every entity in range: the list grows */
            cap = cap ? cap * 2 : 64;
            grown = (near_hit *)lua_newuserdatauv(L, (size_t)cap * sizeof *grown, 0);
            if (n) memcpy(grown, hits, (size_t)n * sizeof *grown);
            lua_replace(L, buf);
            hits = grown;
        }
        hits[n].ent = ent;
        hits[n].d2 = d2;
        n++;
    }
    if (n) qsort(hits, (size_t)n, sizeof hits[0], near_cmp);
    for (i = 0, num = 0; i < n; i++) {
        sh_script_handle h = sh_script_api_handle_of(hits[i].ent);
        if (!h) continue;          /* no memory to record it */
        sh_script_push_entity(L, h);
        lua_rawseti(L, -2, ++num);
    }
    return 1;
}

static void cross(const double a[3], const double b[3], double out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static int push_trace(lua_State *L, const sh_script_engine *e, const sh_script_trace *hit)
{
    lua_createtable(L, 0, 4);
    sh_script_api_push_vec(L, hit->end); lua_pushvalue(L,-1); lua_setfield(L,-3,"pos"); lua_setfield(L,-2,"position");
    sh_script_api_push_vec(L, hit->normal); lua_setfield(L, -2, "normal");
    lua_pushnumber(L, hit->fraction);       lua_setfield(L, -2, "fraction");
    if (hit->fraction < 1 && hit->hit_spawn_id != SH_SCRIPT_SPAWN_ID_NONE &&
        hit->hit_spawn_id != SH_SCRIPT_SPAWN_ID_WORLD && e->resolve) {
        sh_script_api_push_engine_entity(L, e->resolve(hit->hit_spawn_id));
        lua_setfield(L, -2, "entity");
    }
    return 1;
}

static int l_sweep_body(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ai = sh_script_api_entity(L, 1, "sweep_body", NULL);
    float to[3];
    sh_script_trace hit = {0};
    if (!sh_script_api_check_point(L, 2, "sweep_body", "where the actor would finish", to) ||
        !ai || !e || !e->sweep_body || !e->sweep_body(ai, to, &hit)) { lua_pushnil(L); return 1; }
    return push_trace(L, e, &hit);
}

static int l_mask(lua_State *L)
{
    lua_pushinteger(L, ph_mask(L,1,"mask"));
    return 1;
}

uint32_t ph_mask(lua_State *L, int index, const char *call)
{
    if (lua_type(L,index) == LUA_TSTRING) {
        const char *s = sh_script_api_check_text(L,index,call,"a mask name",SH_SCRIPT_TEXT_ANY);
        size_t i;
        for (i=0; i<sizeof ph_masks / sizeof *ph_masks; ++i)
            if (!strcmp(ph_masks[i].name,s)) return ph_masks[i].value;
        sh_script_refuse(L,"\"%s\" has no mask named \"%s\", use a MASK_ or CONTENTS_ name",call,s);
    } else if (lua_isinteger(L,index)) {
        lua_Integer v = lua_tointeger(L,index);
        if (v >= INT32_MIN && v <= UINT32_MAX) return (uint32_t)v;
    }
    sh_script_refuse(L,"\"%s\" needs a 32-bit mask or mask name",call);
    return 0;
}

void ph_options(lua_State *L, int index, const char *call, const char *allowed)
{
    if (lua_gettop(L)>index) sh_script_refuse(L,"\"%s\" takes one final options table",call);
    if (lua_isnoneornil(L,index)) return;
    if (!lua_istable(L,index)) sh_script_refuse(L,"\"%s\" needs options as a table",call);
    lua_pushnil(L);
    while (lua_next(L,index)) {
        const char *key = sh_script_api_check_text(L,-2,call,"an option name",SH_SCRIPT_TEXT_ANY);
        const char *p = allowed;
        size_t n = strlen(key);
        while (*p) {
            size_t size = strcspn(p," ");
            if (size == n && !memcmp(p,key,n)) break;
            p += size + (p[size] != 0);
        }
        if (!*p) sh_script_refuse(L,"\"%s\" has no option \"%s\", use %s",call,key,allowed);
        lua_pop(L,1);
    }
}

static double opt_number(lua_State *L,int index,const char *call,const char *key,double def)
{
    if (lua_isnoneornil(L,index)) return def;
    lua_getfield(L,index,key);
    if (!lua_isnil(L,-1)) def = sh_script_api_check_number(L,-1,call,key);
    lua_pop(L,1);
    return def;
}

int ph_ignored(const ph_query *q, uint32_t sid)
{
    int i;
    for (i=0; i<q->count; i++) if (q->ignore[i] == sid) return 1;
    return 0;
}

void ph_query_options(lua_State *L, int idx, const char *call, ph_query *q)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t *ids;
    int i, n=0, list=0;
    q->axis[0] = q->axis[4] = q->axis[8] = 1;
    if (!lua_isnoneornil(L,idx)) {
        lua_getfield(L,idx,"mask");
        if (!lua_isnil(L,-1)) q->mask = ph_mask(L,-1,call);
        lua_pop(L,1);
        lua_getfield(L,idx,"ignore");
    } else lua_pushnil(L);
    if (lua_isnil(L,-1) && luaL_testudata(L,1,"entity")) { lua_pop(L,1); lua_pushvalue(L,1); }
    if (!lua_isnil(L,-1)) {
        list = lua_istable(L,-1);
        if (list && lua_rawlen(L,-1)>INT_MAX) sh_script_refuse(L,"\"%s\" has too many ignored entities",call);
        n = list ? (int)lua_rawlen(L,-1) : 1;
    }
    /* Keep the buffer rooted until the last native query returns. */
    ids = lua_newuserdatauv(L,sizeof *ids*(size_t)n,0);
    q->ignore = ids;
    for (i=0; i<n; i++) {
        void *ent;
        if (list) lua_rawgeti(L,-2,i+1);
        ent = sh_script_api_entity(L,list ? -1 : -2,call,NULL);
        if (list) lua_pop(L,1);
        if (ent && e && e->spawn_id) ids[q->count++] = e->spawn_id(ent);
    }
    lua_remove(L,-2);
}

void ph_push_contact(lua_State *L, const ph_contact *c)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ent = NULL;
    if (e && e->resolve && c->spawn_id != SH_SCRIPT_SPAWN_ID_NONE && c->spawn_id != SH_SCRIPT_SPAWN_ID_WORLD)
        ent = e->resolve(c->spawn_id);
    sh_script_api_push_vec(L,c->point); lua_setfield(L,-2,"point");
    sh_script_api_push_vec(L,c->normal); lua_setfield(L,-2,"normal");
    lua_pushnumber(L,c->distance); lua_setfield(L,-2,"distance");
    lua_pushnumber(L,c->separation); lua_setfield(L,-2,"separation");
    lua_pushinteger(L,c->type); lua_setfield(L,-2,"type");
    lua_pushinteger(L,c->contents); lua_setfield(L,-2,"content_flags");
    lua_pushinteger(L,c->surface_flags); lua_setfield(L,-2,"surface_flags");
    lua_pushinteger(L,c->surface_type); lua_setfield(L,-2,"surface_type");
    lua_pushinteger(L,c->feature); lua_setfield(L,-2,"model_feature");
    lua_pushinteger(L,c->trace_feature); lua_setfield(L,-2,"trace_feature");
    lua_pushinteger(L,c->physics_id); lua_setfield(L,-2,"physics_id");
    lua_pushinteger(L,c->body); lua_setfield(L,-2,"body");
    if (c->body < 0) { lua_pushinteger(L,-1LL-c->body); lua_setfield(L,-2,"joint"); }
    lua_pushinteger(L,c->self); lua_setfield(L,-2,"self_id");
    lua_pushinteger(L,c->flags); lua_setfield(L,-2,"flags");
    lua_createtable(L,3,0);
    for (int i=0;i<3;i++) { lua_pushnumber(L,c->color[i]/255.0); lua_rawseti(L,-2,i+1); }
    lua_setfield(L,-2,"surface_color");
    if (ent) { sh_script_api_push_engine_entity(L,ent); lua_setfield(L,-2,"entity"); }
    if (ph_host && ph_host->feature) ph_host->feature(L,c,ent);
}

int ph_push_trace(lua_State *L, const ph_trace *hit)
{
    if (!(hit->fraction < 1)) { lua_pushnil(L); return 1; }
    lua_createtable(L,0,19);
    sh_script_api_push_vec(L,hit->end);
    lua_pushvalue(L,-1); lua_setfield(L,-3,"position"); lua_setfield(L,-2,"pos");
    lua_pushnumber(L,hit->fraction); lua_setfield(L,-2,"fraction");
    ph_push_contact(L,&hit->contact);
    return 1;
}

static int query_ray(const ph_query *q, ph_trace *hit)
{
    if (ph_host && ph_host->trace) return ph_host->trace(q,hit);
#ifdef SH_SCRIPT_PURE
    /* Existing SDK suites inject the common point-trace adapter. */
    {
        const sh_script_engine *e=sh_script_api_engine();
        sh_script_trace t = {0};
        uint32_t ignore=q->count?q->ignore[0]:SH_SCRIPT_SPAWN_ID_NONE;
        if (!e || !e->trace || q->box || q->count>1) return 0;
        if (!(q->mask==0x123095 && e->trace_as_demon ? e->trace_as_demon(q->start,q->end,ignore,&t)
                                                      : e->trace(q->start,q->end,ignore,&t))) return 0;
        memcpy(hit->end,t.end,12);
        memcpy(hit->contact.point,t.end,12);
        memcpy(hit->contact.normal,t.normal,12);
        hit->fraction=t.fraction;
        hit->contact.spawn_id=t.hit_spawn_id;
        return 1;
    }
#else
    return 0;
#endif
}

static int l_trace(lua_State *L)
{
    ph_query q = {0};
    ph_trace best = {0};
    float from[3],to[3];
    double radius, samples, dir[3], u[3], v[3], len, up[3]={0,0,1}, side[3]={1,0,0};
    int rays=1,i,k;
    int have = sh_script_api_check_point(L,1,"trace","the start",from);
    have &= sh_script_api_check_point(L,2,"trace","the end",to);
    ph_options(L,3,"trace","ignore mask mins maxs radius samples");
    radius = opt_number(L,3,"trace","radius",0);
    samples = opt_number(L,3,"trace","samples",TRACE_RIM);
    if (radius<0) return sh_script_refuse(L,"\"trace\" needs a radius of 0 or more, got %g",radius);
    if (samples<1 || samples>1024 || samples!=floor(samples))
        return sh_script_refuse(L,"\"trace\" needs 1 to 1024 whole rim samples");
    if (lua_istable(L,3)) {
        lua_getfield(L,3,"mins"); lua_getfield(L,3,"maxs");
        if (!lua_isnil(L,-2) || !lua_isnil(L,-1)) {
            sh_script_api_check_vec(L,-2,"trace","mins",q.bounds);
            sh_script_api_check_vec(L,-1,"trace","maxs",q.bounds+3);
            if (radius || !bounds_valid(q.bounds,q.bounds+3))
                return sh_script_refuse(L,"\"trace\" needs ordered box bounds without a radius");
            q.box=1;
        }
        lua_pop(L,2);
    }
    if (!have) { lua_pushnil(L); return 1; }
    q.mask=0x103085;
    ph_query_options(L,3,"trace",&q);
    for (i=0;i<3;i++) dir[i]=(double)to[i]-from[i];
    len=hypot(hypot(dir[0],dir[1]),dir[2]);
    if (radius>0 && len>1e-6) {
        rays+=(int)samples;
        for (i=0;i<3;i++) dir[i]/=len;
        cross(dir,fabs(dir[2])<0.9?up:side,u);
        len=hypot(hypot(u[0],u[1]),u[2]);
        for (i=0;i<3;i++) u[i]/=len;
        cross(dir,u,v);
    }
    best.fraction=1;
    for (k=0;k<rays;k++) {
        ph_trace t={0};
        double angle=(k-1)*2*PI/samples;
        for (i=0;i<3;i++) {
            double off=k ? radius*(cos(angle)*u[i]+sin(angle)*v[i]) : 0;
            q.start[i]=(float)(from[i]+off); q.end[i]=(float)(to[i]+off);
        }
        if (query_ray(&q,&t) && t.fraction<best.fraction) {
            best=t;
            for (i=0;i<3;i++) best.end[i]=from[i]+(to[i]-from[i])*t.fraction;
        }
    }
    return ph_push_trace(L,&best);
}

static int l_nav_ground(lua_State *L)
{
    const sh_script_engine *e=sh_script_api_engine();
    ph_query q={0};
    ph_trace hit={0};
    double raise, depth, up;
    int have=sh_script_api_check_point(L,1,"ground_below","the position to look under",q.start);
    ph_options(L,2,"ground_below","raise depth min_up mask ignore");
    if (!have) { lua_pushnil(L); return 1; }
    if (lua_isnoneornil(L,2) && e && e->ground) {
        if (e->ground(q.start,q.end)) sh_script_api_push_vec(L,q.end); else lua_pushnil(L);
        return 1;
    }
    raise=opt_number(L,2,"ground_below","raise",16);
    depth=opt_number(L,2,"ground_below","depth",4096);
    up=opt_number(L,2,"ground_below","min_up",0.7);
    if (depth<=0 || up < -1 || up>1) return sh_script_refuse(L,"\"ground_below\" needs positive depth and min_up from -1 to 1");
    q.mask=0x103085;
    ph_query_options(L,2,"ground_below",&q);
    q.start[2]+=(float)raise;
    memcpy(q.end,q.start,12);
    q.end[2]-=(float)depth;
    if (query_ray(&q,&hit) && hit.fraction<1 && hit.contact.normal[2]>=up) sh_script_api_push_vec(L,hit.end);
    else lua_pushnil(L);
    return 1;
}

#define NOTE_MAX       4096        /* bytes of one note */

/* noting() -> true while a development tool listens for notes */
static int l_noting(lua_State *L)
{
    if (lua_gettop(L) > 0) sh_script_refuse(L, "\"noting\" takes no values; call it as noting()");
#ifdef SH_DIAG
    lua_pushboolean(L, sh_diag_note_listening != 0);
#else
    lua_pushboolean(L, 0);
#endif
    return 1;
}

/* note(text): one line for the listener; nothing when none listens */
static int l_note(lua_State *L)
{
    const char *text = sh_script_api_check_text(L, 1, "note", "the note as text", NOTE_MAX);
#ifdef SH_DIAG
    if (sh_diag_note_listening) {
        shs_mod *m = shs_mod_of(L);
        sh_diag_note(m ? m->salt : "", text, strlen(text));
    }
#else
    (void)text;
#endif
    return 0;
}

static int travel_failure(lua_State *L,const char *why)
{
    lua_pushboolean(L,0);
    lua_pushstring(L,why);
    return 2;
}

static int velocity(void *actor,int player,float v[3],int write)
{
    if (player) return write ? sh_script_api_player_set_velocity(actor,v) : sh_script_api_player_get_velocity(actor,v);
    sh_script_earg arg={0};
    if (write) {
        arg=sh_script_earg_vec(v);
        return sh_script_api_event(actor,"setLinearVelocity",&arg,1,NULL);
    }
    if (!sh_script_api_event(actor,"getLinearVelocity",NULL,0,&arg) || arg.type!='v') return 0;
    memcpy(v,arg.v,sizeof arg.v);
    return 1;
}

static int set_view(void *actor,const float angles[3])
{
    sh_script_earg a=sh_script_earg_vec(angles);
    a.type='a';
    return sh_script_api_event(actor,"setViewAngles",&a,1,NULL);
}

static int l_try_travel(lua_State *L)
{
    const sh_script_engine *e=sh_script_api_engine();
    float to[3],old[3],axis[9],saved[9],angles[3]={0},v[3],old_v[3],hp,max_hp;
    int turn=0,speed=0;
    sh_script_trace hit={0};
    sh_script_earg view={0},arg=sh_script_earg_int(0);
    sh_script_api_check_vec(L,2,"try_travel","the destination",to);
    ph_options(L,3,"try_travel","angles yaw velocity");
    if (lua_istable(L,3)) {
        lua_getfield(L,3,"velocity");
        speed=sh_script_api_opt_vec(L,-1,"try_travel","velocity",v);
        lua_getfield(L,3,"angles");
        if (!lua_isnil(L,-1)) { ph_angles(L,-1,"try_travel",angles); turn=1; }
        lua_getfield(L,3,"yaw");
        if (!lua_isnil(L,-1)) {
            if (turn) return sh_script_refuse(L,"try_travel accepts angles or yaw, not both");
            angles[1]=(float)sh_script_api_check_number(L,-1,"try_travel","yaw");
            turn=2;
        }
        lua_pop(L,3);
    }
    void *actor=sh_script_api_entity(L,1,"try_travel",NULL);
    int kind=sh_script_api_kind(actor),player=kind==SH_SCRIPT_KIND_PLAYER || kind==SH_SCRIPT_KIND_DEMON_PLAYER;
    if (!actor) return travel_failure(L,"gone");
    if (!player && kind!=SH_SCRIPT_KIND_AI) return travel_failure(L,"not_actor");
    if (!sh_script_api_health(actor,&hp,&max_hp) || !(hp>0)) return travel_failure(L,"inactive");
    if (!e || !e->landing || !e->place || !e->origin || !e->origin(actor,old) ||
        !e->landing(actor,to,&hit)) return travel_failure(L,"no_hull");
    if (!(hit.fraction>=1)) return travel_failure(L,"blocked");
    if (turn && player) {
        if (!sh_script_api_event(actor,"getViewAngles",&arg,1,&view) || view.type!='v')
            return travel_failure(L,"no_view");
        if (turn==2) { angles[0]=view.v[0]; angles[2]=view.v[2]; }
    } else if (turn) {
        if (!e->body_axis || !e->body_axis(actor,saved)) return travel_failure(L,"no_axis");
        ph_axis(angles,axis);
    }
    if (speed && !velocity(actor,player,old_v,0)) return travel_failure(L,"no_velocity");
    /* All fallible reads precede the first write. Roll back in the same
     * script call if a controller rejects any part of the requested pose. */
    if (!e->place(actor,to,turn && !player ? axis : NULL) ||
        (turn && player && !set_view(actor,angles)) || (speed && !velocity(actor,player,v,1))) {
        int ok=e->place(actor,old,turn && !player ? saved : NULL);
        if (turn && player) ok &= set_view(actor,view.v);
        if (speed) ok &= velocity(actor,player,old_v,1);
        return travel_failure(L,ok ? "rejected" : "restore_failed");
    }
    lua_pushboolean(L,1);
    return 1;
}

static int l_mover_info(lua_State *L)
{
    const sh_script_engine *e=sh_script_api_engine();
    void *ent=sh_script_api_entity(L,1,"mover_info",NULL);
    float pos[3],axis[9];
    sh_script_earg move={0},spin={0};
    int solid,no_push,sync,blocked;
    if (!ent || !e || !e->is_class || e->is_class(ent,"idMover")!=1 ||
        !e->origin || !e->origin(ent,pos) || !e->axis || !e->axis(ent,axis) ||
        !sh_script_api_event(ent,"isMoving",NULL,0,&move) ||
        !sh_script_api_event(ent,"isRotating",NULL,0,&spin)) return sh_script_gone(L,0);
    __try {
        /* idMover::Spawn installs the ParametricMM pusher separately
         * from the clip. A visible model alone cannot carry a rider. */
        void *p=PH_AT(void *,ent,0x808);
        if (p!=(unsigned char *)ent+0x4290) return sh_script_gone(L,0);
        void *clip=PH_AT(void *,p,0x8c0);
        solid=clip && PH_AT(unsigned char,clip,8) && PH_AT(uint32_t,clip,0x10) &&
            (PH_AT(void *,clip,0x60) || PH_AT(int,clip,0xd0)>0);
        no_push=PH_AT(unsigned char,ent,0x4d21) || !PH_AT(unsigned char,p,0x8b8);
        sync=PH_AT(unsigned char,ent,0x4c0c) && PH_AT(int,ent,0xb4c)!=4;
        uint32_t sid=SH_SCRIPT_SPAWN_ID_NONE;
        PH_VIRTUAL(p,70,uint32_t *,uint32_t *)(p,&sid);
        blocked=sid!=SH_SCRIPT_SPAWN_ID_NONE;
    } __except(PH_FAULT) { return sh_script_gone(L,0); }
    lua_createtable(L,0,7);
    lua_pushboolean(L,solid); lua_setfield(L,-2,"has_clip");
    lua_pushboolean(L,no_push); lua_setfield(L,-2,"no_push");
    lua_pushboolean(L,sync); lua_setfield(L,-2,"synchronized");
    lua_pushboolean(L,move.i || spin.i); lua_setfield(L,-2,"moving");
    lua_pushboolean(L,blocked); lua_setfield(L,-2,"blocked");
    sh_script_api_push_vec(L,pos); lua_setfield(L,-2,"position");
    ph_push_angles(L,axis); lua_setfield(L,-2,"angles");
    return 1;
}

#include "script_api_physics_world.gen.h"
#include "../game/game.h"

static void open_physics(lua_State *L)
{
    const float zero[3] = {0};
    sh_script_api_push_vec(L, zero); /* Install Vec3 before the first hook or reflected read. */
    lua_pop(L, 1);
    lua_newtable(L);
    for (size_t i = 0; i < sizeof ph_masks / sizeof *ph_masks; i++) {
        lua_pushinteger(L, ph_masks[i].value);
        lua_setfield(L, -2, ph_masks[i].name);
    }
    lua_setfield(L, LUA_REGISTRYINDEX, "snapmap.namespace.physics");
}

void sh_script_api_world_register(void)
{
    sh_script_api_add_opener(open_physics);
    sh_script_api_add_rows(k_api_physics_world, K_API_PHYSICS_WORLD_COUNT);
    sh_game_register();
#ifndef SH_SCRIPT_PURE
    ph_register_math();
    ph_register_clip();
    ph_register_body();
#endif
}
