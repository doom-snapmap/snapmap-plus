/* script_api_physics_world.c -- the world calls of mod scripts (API version 1):
 *   entities_near(pos, radius) -> the entities within radius, nearest first
 *   trace(from, to, [radius], [ignore]) -> what a line (or a thick line) from
 *                                          `from` to `to` hits, or nil
 *   ground_below(pos) -> the point on the ground under pos, or nil
 *   difficulty() -> the game's difficulty, 0 easy .. 4 nightmare
 *   noting() -> true while a development tool listens for notes
 *   note(text) -> hands the listener one line; does nothing when none listens
 * `pos`, `from` and `to` are positions or entities (their positions). These calls only read, so they work on any
 * entity.
 *
 * Engine paths (script_api_common.h):
 *   entities_near   the spawn ids of every entity number (idGameLocal +0x653F8), each resolved through the game's
 *                   spawn-id lookup and measured from its physics origin
 *   trace           the game's trace query run at once (the SnapMap laser hazard's call shape: a point trace against
 *                   the world, players and demons, contents 0x103085). With a radius the line is thick: nine
 *                   parallel traces, one on the line and eight around it, and the nearest hit is the answer. With
 *                   "demon" as the fifth value a Blocking Box with Block Demons ticked (contents gain 0x20010)
 *                   also stops the line, so a script that places or flies a demon honours the map's blocking volumes
 *   ground_below    the same trace straight down from 16 inches above pos for 4,096 inches; the first surface hit
 *                   counts when its normal is at least 0.7 up (sh_script_api_ground_trace); no navigation areas
 *   difficulty      idGameLocal vtable +0x670 (VK 0x140391A80, GL 0x140391350): the g_gameDifficulty cvar when set,
 *                   else the game's current difficulty
 *   noting, note    the diagnostic build's listener (diag_status.h: sh_diag_note, sh_diag_note_listening); a
 *                   release build has neither, so noting() is false and note() does nothing
 * The time and log calls (now, after, every, run, wait, print, warn) are the runtime's (script_lib_base.c). */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../../script_api_common.h"
#include "../../script_internal.h"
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
    out->content_mask = OVERLAP_ALL_MASK;
    out->max_results = OVERLAP_DEFAULT_MAX;
    out->nignore = 0;
    if (lua_isnoneornil(L, idx)) return;
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs options as a table, got %s", call, luaL_typename(L, idx));
    lua_getfield(L, idx, "content_mask");
    if (!lua_isnil(L, -1)) {
        double v = sh_script_api_check_number(L, -1, call, "content_mask");
        if (!(v >= 0.0 && v <= 4294967295.0))
            sh_script_refuse(L, "\"%s\" needs content_mask between 0 and 0xFFFFFFFF, got %g", call, v);
        out->content_mask = (uint32_t)v;
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "max_results");
    if (!lua_isnil(L, -1)) {
        double v = sh_script_api_check_number(L, -1, call, "max_results");
        if (!(v >= 1.0))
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
                if (ent && e && e->spawn_id && out->nignore < OVERLAP_IGNORE_MAX) {
                    uint32_t sid = e->spawn_id(ent);
                    if (sid != SH_SCRIPT_SPAWN_ID_NONE && sid != SH_SCRIPT_SPAWN_ID_WORLD && !ignored_id(out, sid))
                        out->ignore[out->nignore++] = sid;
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
    sh_script_api_push_vec(L, hit->end);    lua_setfield(L, -2, "position");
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

static int l_trace(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float from[3], to[3];
    double radius = 0;
    uint32_t ignore = SH_SCRIPT_SPAWN_ID_NONE;
    sh_script_trace best, t;
    int have_from, have_to, rays, k, have = 0, as_demon = 0;
    double dir[3], u[3], v[3], len, up[3] = { 0, 0, 1 }, side[3] = { 1, 0, 0 };
    have_from = sh_script_api_check_point(L, 1, "trace", "where the line starts", from);
    have_to = sh_script_api_check_point(L, 2, "trace", "where the line ends", to);
    if (sh_script_api_opt_number(L, 3, "trace", "the radius", &radius) && !(radius >= 0))
        sh_script_refuse(L, "\"trace\" needs a radius of 0 or more, got %g", radius);
    if (!lua_isnoneornil(L, 4)) {
        void *ent = sh_script_api_entity(L, 4, "trace", NULL);
        if (ent && e && e->spawn_id) ignore = e->spawn_id(ent);
    } else if (luaL_testudata(L, 1, "entity")) {
        void *ent = sh_script_api_entity(L, 1, "trace", NULL);   /* a line from an entity does not hit it */
        if (ent && e && e->spawn_id) ignore = e->spawn_id(ent);
    }
    if (!lua_isnoneornil(L, 5)) {
        const char *as = lua_type(L, 5) == LUA_TSTRING ? lua_tostring(L, 5) : NULL;
        if (!as || strcmp(as, "demon"))
            sh_script_refuse(L, "\"trace\" takes \"demon\" as its fifth value (a line stopped by what stops a demon), "
                                "or nothing");
        as_demon = 1;
    }
    if (!have_from || !have_to || !e || !e->trace) { lua_pushnil(L); return 1; }
    dir[0] = (double)to[0] - from[0]; dir[1] = (double)to[1] - from[1]; dir[2] = (double)to[2] - from[2];
    len = sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    rays = radius > 0 && len > 1e-6 ? 1 + TRACE_RIM : 1;
    if (rays > 1) {
        for (k = 0; k < 3; k++) dir[k] /= len;
        cross(dir, fabs(dir[2]) < 0.9 ? up : side, u);
        len = sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        for (k = 0; k < 3; k++) u[k] /= len;
        cross(dir, u, v);
    }
    memset(&best, 0, sizeof best);
    best.fraction = 1.0f;
    for (k = 0; k < rays; k++) {
        float a[3], b[3];
        int j;
        double off[3] = { 0, 0, 0 };
        if (k > 0) {
            double ang = (k - 1) * (2.0 * PI / TRACE_RIM);
            for (j = 0; j < 3; j++) off[j] = radius * (cos(ang) * u[j] + sin(ang) * v[j]);
        }
        for (j = 0; j < 3; j++) { a[j] = (float)(from[j] + off[j]); b[j] = (float)(to[j] + off[j]); }
        if (!(as_demon && e->trace_as_demon ? e->trace_as_demon(a, b, ignore, &t) : e->trace(a, b, ignore, &t))) continue;
        have = 1;
        if (t.fraction < best.fraction) {
            best = t;
            for (j = 0; j < 3; j++) best.end[j] = from[j] + (to[j] - from[j]) * t.fraction;   /* on the line itself */
        }
    }
    if (!have || !(best.fraction < 1.0f)) { lua_pushnil(L); return 1; }
    return push_trace(L, e, &best);
}

/* ground_below(pos) -> the point on the ground under pos, or nil */
static int l_nav_ground(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    float pos[3], at[3];
    if (!sh_script_api_check_point(L, 1, "ground_below", "the position to look under", pos) || !e || !e->ground ||
        !e->ground(pos, at)) {
        lua_pushnil(L);
        return 1;
    }
    sh_script_api_push_vec(L, at);
    return 1;
}

/* difficulty() -> 0 easy, 1 medium, 2 hard, 3 ultra-violent, 4 nightmare;
 * nil when the game's difficulty cannot be read */
static int l_difficulty(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    int level = 0;
    if (lua_gettop(L) > 0) sh_script_refuse(L, "\"difficulty\" takes no values; call it as difficulty()");
    if (!e || !e->difficulty || !e->difficulty(&level)) { lua_pushnil(L); return 1; }
    lua_pushinteger(L, level);
    return 1;
}

#define NOTE_MAX       4096        /* bytes of one note */
#define TIME_SCALE_MIN 0.01
#define TIME_SCALE_MAX 10.0

static int g_time_dirty;

void sh_script_time_changed(void) { g_time_dirty = 1; }

void sh_script_time_reset(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!g_time_dirty) return;
    g_time_dirty = 0;
    if (!e) return;
    if (e->time_reset) {
        (void)e->time_reset();
    } else {
        if (e->time_exit_slowmo) (void)e->time_exit_slowmo();
        if (e->time_set_scale) (void)e->time_set_scale(1.0f);
    }
}

static double check_time_scale(lua_State *L, int arg, const char *call)
{
    double s = sh_script_api_check_number(L, arg, call, "the time scale");
    if (!(s >= TIME_SCALE_MIN && s <= TIME_SCALE_MAX))
        sh_script_refuse(L, "\"%s\" needs a time scale between %g and %g, got %g",
                         call, TIME_SCALE_MIN, TIME_SCALE_MAX, s);
    return s;
}

static double opt_nonneg_field(lua_State *L, int tbl, const char *field, const char *call)
{
    double v = 0.0;
    lua_getfield(L, tbl, field);
    if (!lua_isnil(L, -1)) {
        v = sh_script_api_check_number(L, -1, call, field);
        if (!(v >= 0.0))
            sh_script_refuse(L, "\"%s\" needs %s of 0 or more, got %g", call, field, v);
    }
    lua_pop(L, 1);
    return v;
}

/* time_scale([scale]) -> reads current gameplay time scale, or sets it immediately */
static int l_time_scale(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (lua_isnoneornil(L, 1)) {
        float scale = 1.0f;
        if (!e || !e->time_get_scale || !e->time_get_scale(&scale)) { lua_pushnil(L); return 1; }
        lua_pushnumber(L, (lua_Number)scale);
        return 1;
    }
    {
        double scale = check_time_scale(L, 1, "time_scale");
        int ok = e && e->time_set_scale && e->time_set_scale((float)scale);
        if (ok) g_time_dirty = 1;
        lua_pushboolean(L, ok);
        return 1;
    }
}

/* start_slow_motion(scale [, { ease_in, duration, ease_out }]) -> starts eased native slow-motion */
static int l_start_slow_motion(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    double scale = check_time_scale(L, 1, "start_slow_motion");
    double ease_in = 0.0, duration = 0.0, ease_out = 0.0;
    int ok;
    if (!lua_isnoneornil(L, 2)) {
        if (lua_type(L, 2) != LUA_TTABLE)
            sh_script_refuse(L, "\"start_slow_motion\" needs options as a table, got %s", luaL_typename(L, 2));
        ease_in  = opt_nonneg_field(L, 2, "ease_in",  "start_slow_motion");
        duration = opt_nonneg_field(L, 2, "duration", "start_slow_motion");
        ease_out = opt_nonneg_field(L, 2, "ease_out", "start_slow_motion");
    }
    ok = e && e->time_start_slowmo &&
         e->time_start_slowmo((float)scale, (float)ease_in, (float)duration, (float)ease_out);
    if (ok) g_time_dirty = 1;
    lua_pushboolean(L, ok);
    return 1;
}

/* stop_slow_motion([immediate]) -> exits slow-motion (smoothly over ease_out, or snapping to 1.0 if immediate) */
static int l_stop_slow_motion(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    int immediate = 0, ok = 0;
    if (!lua_isnoneornil(L, 1)) {
        if (lua_type(L, 1) != LUA_TBOOLEAN)
            sh_script_refuse(L, "\"stop_slow_motion\" needs immediate as true or false, got %s", luaL_typename(L, 1));
        immediate = lua_toboolean(L, 1);
    }
    if (immediate) {
        if (e && e->time_reset) ok = e->time_reset();
        else if (e && e->time_set_scale) {
            if (e->time_exit_slowmo) (void)e->time_exit_slowmo();
            ok = e->time_set_scale(1.0f);
        }
        if (ok) g_time_dirty = 0;
    } else {
        ok = e && e->time_exit_slowmo && e->time_exit_slowmo();
    }
    lua_pushboolean(L, ok);
    return 1;
}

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

#include "script_api_physics_world.gen.h"
#include "script_api_game_rules.gen.h"

void sh_script_api_world_register(void)
{
    sh_script_api_add_rows(k_api_physics_world, K_API_PHYSICS_WORLD_COUNT);
    sh_script_api_add_rows(k_api_game_rules, K_API_GAME_RULES_COUNT);
    sh_script_api_add_closer(sh_script_time_reset);
}
