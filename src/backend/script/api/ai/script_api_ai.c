/* script_api_ai.c -- the AI Lua bindings of mod scripts (script_api_ai.h).
 *
 * The Lua side checks every argument and the caller's ownership first, then makes its engine calls through
 * the seam (sh_script_ai_engine) and never raises after one. Pure tables, math and registries live in
 * script_ai_state.c; the engine side and detours live in script_ai_hooks.c. */
#include <windows.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../../common/text.h"
#include "script_api_ai_internal.h"
#include "script_ai_modifiers.h"
#include "script_wound_spheres.h"
#include "../../script_sdk.h"
#include "../../script_runtime.h"
#include "../../../diag_status.h"
#include "../../script_api_common.h"
#include "../render/script_api_combat.h"
#include "../../script_internal.h"
#include "../../../../third_party/lua/lauxlib.h"

/* ------------------------------------------------------------- per demon */

#define AI_ANY         3.0e38f   /* no upper bound: a setting may be as large as the script asks */
#define AI_FOLLOW_MIN  32.0f     /* move_to_entity re-aims when the target moved this far */

typedef struct {
    sh_script_handle target;
    float goal[3], length, (*points)[3];
    uint32_t round;
    int key, with_points, status, count;
} ai_path_read;

typedef struct ai_rec {
    sh_script_handle handle;
    ai_path_read *paths;
    int path_count, path_cap;
    uint32_t path_frame, path_round;
    int        native_path;
    int        scripted_search;  /* release(true) until the next claim or ordinary release */
    int        empty_order;
    uint32_t   order_frame;
    int        aborts_sent;      /* setScriptAbort 0 0 and setScriptAbortFlags 0 0 posted */
    int        walk;             /* walk state last set, 0 none */
    sh_ai_move move;
    sh_script_handle pursuit_entity;  /* only the action reference this script supplied */
    int        has_dest;
    int        move_dimensions;
    float      dest[3];
    float      tolerance;
    int        facing;           /* a face order is standing: 1 an entity, 2 a position */
    int        held_turn;        /* script's standing idle turn type + 1, zero without a hold */
    sh_script_handle face_ent;
    float      face_pos[3];
    unsigned   hand_noted;       /* equip notes already given, a bit per hand */
    unsigned   turn_noted;       /* hold notes already given, a bit per idle turn type */
    sh_script_handle focus_noted; /* the last entity the focus guard refused and reported */
    char      *wait_dest;        /* a held-back animation order (malloc'd node names; NULL: none) */
    char      *wait_via;
    int        wait_kind;        /* its SH_AI_ORDER_ kind */
    int        eternal_interrupts; /* ai:eternal_interrupts(): orders carry DOOM Eternal's interrupt mode */
} ai_rec;

#define AI_TURN_DONE_DEG 10.0f   /* turn_done: facing within this many degrees of the face target */

/* One record per demon a script drives, each allocated once and reused when
 * its demon is gone; the list grows with the demons alive. A record's index
 * is stable (it keys the path queries). Game thread only. */
static ai_rec **g_recs;
static int g_nrecs, g_crecs;
static const sh_script_ai_engine *g_engine;

static void force_via_reset(void);
static void actor_gone(sh_script_handle h, uint32_t spawn_id);

static void anim_wait_drop(ai_rec *r)
{
    free(r->wait_dest);
    free(r->wait_via);
    r->wait_dest = r->wait_via = NULL;
}

static void drop_actor_paths(ai_rec *r)
{
    for (int i = 0; i < r->path_count; i++) free(r->paths[i].points);
    free(r->paths);
    r->paths = NULL;
    r->path_count = r->path_cap = 0;
}

static void end_pursuit(void *ai, ai_rec *r)
{
    if (r->pursuit_entity) {
        void *target = g_engine->entity(r->pursuit_entity);
        if (ai && target) g_engine->replace_action_entity(ai, target, NULL);
        r->pursuit_entity = 0;
    }
}

static void end_pursuits(void)
{
    for (int i = 0; i < g_nrecs; i++) {
        ai_rec *r = g_recs[i];
        if (r->pursuit_entity) end_pursuit(g_engine->entity(r->handle), r);
    }
}

void sh_script_ai_set_engine(const sh_script_ai_engine *engine)
{
    if (g_engine != engine) end_pursuits();
    g_engine = engine;
}

void sh_script_ai_reset(void)
{
    int i;
    end_pursuits();
    for (i = 0; i < g_nrecs; i++) {
        anim_wait_drop(g_recs[i]);
        drop_actor_paths(g_recs[i]);
        memset(g_recs[i], 0, sizeof *g_recs[i]);
    }
#ifndef SH_SCRIPT_PURE
    sh_ai_wound_meshes_remove(SH_SCRIPT_SPAWN_ID_NONE);
#endif
    sh_ai_remove_wound_effects(SH_SCRIPT_SPAWN_ID_NONE);
    sh_wound_spheres_close();
    force_via_reset();
    sh_ai_pain_records_reset();
    sh_wound_count_reset();
}

/* The record of `h` (made when missing); a record whose handle no longer
 * belongs to this map is reused, else the list grows. NULL only without
 * memory. */
static int rec_slot(sh_script_handle h)
{
    int i, free_slot = -1;
    for (i = 0; i < g_nrecs; i++) {
        if (g_recs[i]->handle == h) return i;
        if (free_slot < 0 && (!g_recs[i]->handle || !sh_script_handle_known(g_recs[i]->handle))) free_slot = i;
    }
    if (free_slot < 0) {
        ai_rec *r = (ai_rec *)calloc(1, sizeof *r);
        if (!r) return -1;
        if (g_nrecs == g_crecs) {
            int cap = g_crecs ? g_crecs * 2 : 64;
            ai_rec **grown = (ai_rec **)realloc(g_recs, (size_t)cap * sizeof *grown);
            if (!grown) { free(r); return -1; }
            g_recs = grown;
            g_crecs = cap;
        }
        g_recs[g_nrecs] = r;
        free_slot = g_nrecs++;
    }
    anim_wait_drop(g_recs[free_slot]);
    drop_actor_paths(g_recs[free_slot]);
    memset(g_recs[free_slot], 0, sizeof *g_recs[free_slot]);
    g_recs[free_slot]->handle = h;
    return free_slot;
}

static ai_rec *rec_of(sh_script_handle h)
{
    int i = rec_slot(h);
    return i < 0 ? NULL : g_recs[i];
}

static int rec_index(const ai_rec *r)
{
    int i;
    for (i = 0; i < g_nrecs; i++) if (g_recs[i] == r) return i;
    return 0;
}

/* ------------------------------------------------------------- arguments */

static sh_ai_arg arg_i(int v) { sh_ai_arg a; memset(&a, 0, sizeof a); a.type = 'i'; a.i = v; return a; }
static sh_ai_arg arg_b(int v) { sh_ai_arg a; memset(&a, 0, sizeof a); a.type = 'b'; a.i = v ? 1 : 0; return a; }
static sh_ai_arg arg_f(float v) { sh_ai_arg a; memset(&a, 0, sizeof a); a.type = 'f'; a.f = v; return a; }
static sh_ai_arg arg_s(char t, const char *s) { sh_ai_arg a; memset(&a, 0, sizeof a); a.type = t; a.s = s; return a; }
static sh_ai_arg arg_e(void *e) { sh_ai_arg a; memset(&a, 0, sizeof a); a.type = 'e'; a.ent = e; return a; }
static sh_ai_arg arg_anim(void) { sh_ai_arg a; memset(&a, 0, sizeof a); a.type = '4'; return a; }
static sh_ai_arg arg_v(const float v[3])
{
    sh_ai_arg a;
    memset(&a, 0, sizeof a);
    a.type = 'v';
    a.v[0] = v[0]; a.v[1] = v[1]; a.v[2] = v[2];
    return a;
}

/* Run a catalogue event; 1 when the engine ran it. */
static int run(void *ent, int ev, const sh_ai_arg *args, int n, double *ret)
{
    if (!sh_ai_args_fit(SH_AI_EVENTS[ev].format, args, n)) return 0;
    return g_engine->event(ent, ev, args, n, ret);
}

/* A position at `idx`: a table {x=, y=, z=} or {x, y, z}. Raises a plain
 * error naming `call` otherwise. */
static void check_vec(lua_State *L, int idx, const char *call, float out[3])
{
    static const char *keys[3] = { "x", "y", "z" };
    int k;
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs a position (a table with x, y and z), got %s", call,
                         lua_isnoneornil(L, idx) ? "nothing" : luaL_typename(L, idx));
    for (k = 0; k < 3; k++) {
        int isnum = 0;
        lua_Number v;
        lua_getfield(L, idx, keys[k]);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, idx, k + 1); }
        v = lua_tonumberx(L, -1, &isnum);
        lua_pop(L, 1);
        if (!isnum || v != v || v > 1e7 || v < -1e7)
            sh_script_refuse(L, "\"%s\" needs a position with a number for %s", call, keys[k]);
        out[k] = (float)v;
    }
}

static void push_vec(lua_State *L, const float v[3])
{
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, v[0]); lua_setfield(L, -2, "x");
    lua_pushnumber(L, v[1]); lua_setfield(L, -2, "y");
    lua_pushnumber(L, v[2]); lua_setfield(L, -2, "z");
    lua_getfield(L, LUA_REGISTRYINDEX, "snapmap.Vec3");
    lua_setmetatable(L, -2);
}

static int is_entity(lua_State *L, int idx)
{
    return lua_type(L, idx) == LUA_TUSERDATA && luaL_testudata(L, idx, "entity") != NULL;
}

/* The demon a call acts on: argument 1 must be an idAI2 (any demon of
 * the map). Returns NULL when the entity was removed (the call then
 * answers nil). Raises a plain error otherwise. */
static void *self_ai(lua_State *L, const char *call, sh_script_handle *h_out)
{
    uint64_t h = sh_script_check_entity(L, 1, call);
    void *ent;
    if (!g_engine)
        sh_script_refuse(L, "\"%s\" is not available in this session (Snapmap+ could not find the game's AI "
                         "functions; see the backend log)", call);
    if (!h) return NULL;
    ent = g_engine->entity((sh_script_handle)h);
    if (!ent) return NULL;
    if (!g_engine->is_ai(ent))
        sh_script_refuse(L, "\"%s\" works only on a demon, and this entity is not one", call);
    if (h_out) *h_out = (sh_script_handle)h;
    return ent;
}

/* An entity argument at `idx` that may be any entity (a player, another
 * demon). NULL when it was removed. */
static void *other_entity(lua_State *L, int idx, const char *call)
{
    uint64_t h = sh_script_check_entity(L, idx, call);
    return h ? g_engine->entity((sh_script_handle)h) : NULL;
}

/* The focus guard: an entity is a focus only when its origin is finite and within +-1e7 and it is not the
 * demon itself. idFocusInfo::Update (VK 0x1404C78C0 / 0x1404C9380, GL 0x1404C6290 / 0x1404C7D50) checks for
 * NaN only, so an absurd point reaches the joint chain and logs "has an NaN focus point!" every frame. */
static int focus_entity_ok(void *ai, void *ent)
{
    float o[3];
    int k;
    if (ent == ai || !g_engine->origin(ent, o)) return 0;
    for (k = 0; k < 3; k++) if (o[k] != o[k] || o[k] > 1e7f || o[k] < -1e7f) return 0;
    return 1;
}

/* The guard's refusal, said once per refused entity in the mod's script log: the call, the entity's decl name and
 * the origin it read, so a bench can tell a refused focus from one never asked for. */
static void focus_refused(lua_State *L, ai_rec *r, void *ai, void *ent, const char *call)
{
    const sh_script_engine *ce = sh_script_api_engine();
    sh_script_handle h = g_engine->handle_of(ent);
    char name[160] = "?", line[400];
    float o[3] = { 0, 0, 0 };
    int got;
    if (!r || r->focus_noted == h) return;
    r->focus_noted = h;
    if (ce && ce->def_name) ce->def_name(ent, name, sizeof name);
    got = g_engine->origin(ent, o);
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "\"%s\": %s is no focus for this demon (%s), so the aim focus is cleared instead", call,
                ent == ai ? "the demon itself" : name,
                ent == ai ? "a zero direction" : !got ? "its origin cannot be read" : "its origin is not a point of the world");
    if (ent != ai && got) {
        size_t n = strlen(line);
        _snprintf_s(line + n, sizeof line - n, _TRUNCATE, "; origin %g %g %g", o[0], o[1], o[2]);
    }
    shs_log(shs_mod_of(L), line);
}

/* A target at `idx`: an entity (its origin) or a position. Returns 1 with
 * the point, 0 when the entity was removed. *ent_out gets the entity. */
static int target_point(lua_State *L, int idx, const char *call, float out[3], void **ent_out)
{
    if (ent_out) *ent_out = NULL;
    if (is_entity(L, idx)) {
        void *e = other_entity(L, idx, call);
        if (!e || !g_engine->origin(e, out)) return 0;
        if (ent_out) *ent_out = e;
        return 1;
    }
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs an entity or a position, got %s", call,
                         lua_isnoneornil(L, idx) ? "nothing" : luaL_typename(L, idx));
    check_vec(L, idx, call, out);
    return 1;
}

/* Check that `idx` holds an entity or a position, without the engine. */
static void check_target(lua_State *L, int idx, const char *call)
{
    float v[3];
    if (is_entity(L, idx)) { sh_script_check_entity(L, idx, call); return; }
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" needs an entity or a position, got %s", call,
                         lua_isnoneornil(L, idx) ? "nothing" : luaL_typename(L, idx));
    check_vec(L, idx, call, v);
}

static int opt_bool_field(lua_State *L, int idx, const char *key)
{
    int v;
    lua_getfield(L, idx, key);
    v = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
}

static float opt_num_field(lua_State *L, int idx, const char *key, float dflt, const char *call, float lo, float hi)
{
    float v = dflt;
    lua_getfield(L, idx, key);
    if (!lua_isnil(L, -1)) {
        int isnum = 0;
        lua_Number n = lua_tonumberx(L, -1, &isnum);
        if (!isnum || n != n || n < lo || n > hi) {
            if (hi >= AI_ANY) sh_script_refuse(L, "\"%s\": %s must be a number of at least %g", call, key, (double)lo);
            sh_script_refuse(L, "\"%s\": %s must be a number from %g to %g", call, key, (double)lo, (double)hi);
        }
        v = (float)n;
    }
    lua_pop(L, 1);
    return v;
}

static float opt_tolerance(lua_State *L, int idx, const char *call)
{
    lua_Number t;
    if (lua_isnoneornil(L, idx)) return 0.0f;
    if (lua_type(L, idx) != LUA_TNUMBER)
        sh_script_refuse(L, "\"%s\" needs a number of inches as its tolerance, got %s", call, luaL_typename(L, idx));
    t = lua_tonumber(L, idx);
    if (t != t || t < 0 || t > 4096)
        sh_script_refuse(L, "\"%s\" needs a tolerance from 0 to 4096 inches", call);
    return (float)t;
}

/* The flags table of move_to and move_to_entity. */
typedef struct move_flags { int run, aim; } move_flags;
static move_flags check_flags(lua_State *L, int idx, const char *call)
{
    move_flags f = { 0, 0 };
    if (lua_isnoneornil(L, idx)) return f;
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" takes its options as a table, as { run = true }, got %s", call, luaL_typename(L, idx));
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        if (!k || (strcmp(k, "run") && strcmp(k, "strafe") && strcmp(k, "aim_while_moving") &&
                   (strcmp(call, "move_to_entity") || strcmp(k, "replan")) &&
                   (strcmp(call, "pursue") || (strcmp(k, "radius") && strcmp(k, "stop_at_target")))))
            sh_script_refuse(L, "\"%s\" knows the options run, strafe and aim_while_moving, not \"%s\"", call,
                             k ? k : "?");
        lua_pop(L, 1);
    }
    f.run = opt_bool_field(L, idx, "run");
    f.aim = opt_bool_field(L, idx, "strafe") || opt_bool_field(L, idx, "aim_while_moving");
    return f;
}

/* ------------------------------------------------- a step of the engine's */

int sh_ai_route_has_traversal(const sh_ai_flight_node *nodes, int count, int next)
{
    int i;
    if (!nodes || next < 0 || next > count) return 0;
    for (i = next > 0 ? next - 1 : 0; i < count; ++i)
        if (nodes[i].traversal >= 0) return 1;
    return 0;
}

int sh_ai_step_in_flight(const sh_ai_step_state *s)
{
    return s && s->moving && s->waiting &&
           (s->stage == SH_AI_STAGE_MOVE_STEP || s->stage == SH_AI_STAGE_ARRIVAL ||
            s->stage == SH_AI_STAGE_ARRIVAL_SOFT);
}

/* 1 with the state when a step animation of the engine's is in flight on the
 * demon (a turn in place, a step or an arrival of a move). */
static int step_in_flight(void *ai, sh_ai_step_state *st)
{
    memset(st, 0, sizeof *st);
    st->idle_turn = -1;
    if (!g_engine->step_state || g_engine->step_state(ai, st) != 1) return 0;
    return sh_ai_step_in_flight(st);
}

/* ----------------------------------------------------------- the park */

/* Park the demon for script control: the engine side marks it, and the
 * abort flags are cleared once. Returns its record, or NULL when the
 * engine refused to park it (the call then does nothing). */
static ai_rec *park_body(void *ai, sh_script_handle h, int scripted_combat)
{
    ai_rec *r = rec_of(h);
    if (!r || r->native_path) return NULL;
    if (!g_engine->park(ai, scripted_combat)) return NULL;
    r->scripted_search = 0;
    if (!r->aborts_sent) {
        sh_ai_arg a[2];
        a[0] = arg_b(0); a[1] = arg_b(0);
        if (run(ai, SH_AI_EV_SET_SCRIPT_ABORT, a, 2, NULL) & run(ai, SH_AI_EV_SET_SCRIPT_ABORT_FLAGS, a, 2, NULL))
            r->aborts_sent = 1;
    }
    return r;
}

static ai_rec *park(void *ai, sh_script_handle h)
{
    return park_body(ai, h, 0);
}

static void set_walk(void *ai, ai_rec *r, int state)
{
    sh_ai_arg a = arg_i(state);
    if (r->walk == state) return;
    if (run(ai, SH_AI_EV_SET_WALK_STATE, &a, 1, NULL)) r->walk = state;
}

/* Aim at the current enemy while moving (2016 locomotion strafes when the
 * aim focus is off the travel direction). */
static void aim_enemy(void *ai)
{
    void *enemy = g_engine->enemy(ai);
    sh_ai_arg a[4];
    if (!enemy) return;
    a[0] = arg_e(enemy); a[1] = arg_b(1); a[2] = arg_b(1); a[3] = arg_i(SH_AI_AIMPOINT_CENTER);
    run(ai, SH_AI_EV_SET_FOCUS, a, 4, NULL);
}

/* MoveToEntity checks the action entity independently of its destination. Native sequences supply their own. */
static int issue_entity_move(void *ai, ai_rec *r, sh_ai_arg args[5])
{
    sh_script_handle target = g_engine->handle_of(args[0].ent);
    void *before = r->pursuit_entity ? g_engine->entity(r->pursuit_entity) : NULL;
    int bound;
    if (!target || !g_engine->replace_action_entity) return 0;
    bound = g_engine->replace_action_entity(ai, before, args[0].ent);
    if (!bound && before) {
        r->pursuit_entity = 0;
        bound = g_engine->replace_action_entity(ai, NULL, args[0].ent);
    }
    if (bound < 0) return 0;
    if (!run(ai, SH_AI_EV_MOVE_TO_ENTITY, args, 5, NULL)) {
        if (bound && g_engine->entity(r->handle) == ai && g_engine->entity(target) == args[0].ent) {
            void *previous = r->pursuit_entity ? g_engine->entity(r->pursuit_entity) : NULL;
            g_engine->replace_action_entity(ai, args[0].ent, previous);
        }
        return 0;
    }
    r->pursuit_entity = bound ? target : 0;
    return 1;
}

static int issue_move(void *ai, ai_rec *r, sh_ai_arg goal, float tol, move_flags f, int arrival)
{
    sh_ai_arg a[5];
    float zero[3] = { 0, 0, 0 };
    int point = goal.type == 'v';
    set_walk(ai, r, f.run ? SH_AI_WALKSTATE_RUNNING : SH_AI_WALKSTATE_WALKING);
    if (f.aim) aim_enemy(ai);
    a[0] = goal; a[1] = arg_i(arrival); a[2] = arg_f(tol > 0 ? tol : 0.1f);
    a[3] = arg_b(0); a[4] = arg_v(zero);
    if (point) {
        if (!run(ai, SH_AI_EV_MOVE_TO_POINT, a, 5, NULL)) return 0;
        end_pursuit(ai, r);
    } else if (!issue_entity_move(ai, r, a)) return 0;
    anim_wait_drop(r);     /* the move's own animations take the web: an order still held back is over */
    r->held_turn = 0;
    sh_ai_move_issue(&r->move, g_engine->frame());
    /* The entity event tracks its own destination and reached distance. */
    r->has_dest = point;
    if (point) {
        memcpy(r->dest, goal.v, sizeof r->dest);
        if (!r->move_dimensions) r->move_dimensions = g_engine->flies && g_engine->flies(ai) ? 3 : 2;
    }
    r->tolerance = tol;
    return 1;
}

/* ---------------------------------------------------------- the calls */

/* ai:move_to(pos, [tolerance], [flags]) -> true when the order was given */
static int l_move_to(lua_State *L)
{
    sh_script_handle h = 0;
    float dest[3], tol;
    move_flags f;
    void *ai;
    ai_rec *r;
    check_vec(L, 2, "move_to", dest);
    tol = opt_tolerance(L, 3, "move_to");
    f = check_flags(L, 4, "move_to");
    ai = self_ai(L, "move_to", &h);
    if (!ai || !(r = park(ai, h))) { lua_pushboolean(L, 0); return 1; }
    lua_pushboolean(L, issue_move(ai, r, arg_v(dest), tol, f, SH_AI_ARRIVAL_STOP));
    return 1;
}

/* ai:move_to_entity(e, [tolerance], [flags]): a move to the entity's position, reissued when it has moved
 * AI_FOLLOW_MIN inches (or the tolerance, if larger) from the last order's point or the last move ended. */
static int l_move_to_entity(lua_State *L)
{
    sh_script_handle h = 0;
    float to[3], tol, replan;
    move_flags f;
    void *ai, *target;
    ai_rec *r;
    double dx, dy, dz, gap;
    sh_script_check_entity(L, 2, "move_to_entity");
    tol = opt_tolerance(L, 3, "move_to_entity");
    f = check_flags(L, 4, "move_to_entity");
    replan = lua_istable(L, 4) ? opt_num_field(L, 4, "replan", AI_FOLLOW_MIN, "move_to_entity", 0, AI_ANY) : AI_FOLLOW_MIN;
    ai = self_ai(L, "move_to_entity", &h);
    if (!ai) { lua_pushboolean(L, 0); return 1; }
    target = other_entity(L, 2, "move_to_entity");
    if (!target || !g_engine->origin(target, to) || !(r = park(ai, h))) { lua_pushboolean(L, 0); return 1; }
    if (r->has_dest && r->move.state == SH_AI_MOVE_RUNNING) {
        dx = to[0] - r->dest[0]; dy = to[1] - r->dest[1]; dz = to[2] - r->dest[2];
        gap = tol > replan ? tol : replan;
        if (dx * dx + dy * dy + dz * dz < gap * gap) { lua_pushboolean(L, 1); return 1; }
    }
    lua_pushboolean(L, issue_move(ai, r, arg_v(to), tol, f, SH_AI_ARRIVAL_STOP));
    return 1;
}

static int action(lua_State *L, int ok)
{
    lua_pushboolean(L, ok);
    return 1;
}

/* ai:pursue(entity, [opts]) follows the engine's moving entity goal. */
static int l_pursue(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai, *target;
    ai_rec *r;
    float tol;
    move_flags flags;
    sh_script_check_entity(L, 2, "pursue");
    if (lua_isnoneornil(L, 3)) { lua_settop(L, 2); lua_newtable(L); }
    flags = check_flags(L, 3, "pursue");
    tol = opt_num_field(L, 3, "radius", 0, "pursue", 0, 4096);
    lua_getfield(L, 3, "stop_at_target");
    if (!lua_isnil(L, -1) && !lua_isboolean(L, -1))
        sh_script_refuse(L, "\"pursue\" needs true or false for stop_at_target");
    ai = self_ai(L, "pursue", &h);
    target = other_entity(L, 2, "pursue");
    if (!sh_script_api_can_reference(ai, target) || !(r = park(ai, h))) { lua_pushboolean(L, 0); return 1; }
    lua_pushboolean(L, issue_move(ai, r, arg_e(target), tol, flags,
                                 lua_toboolean(L, -1) ? SH_AI_ARRIVAL_STOP : SH_AI_ARRIVAL_CONTINUE));
    return 1;
}

/* ai:stop() */
static int l_stop(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai = self_ai(L, "stop", &h);
    ai_rec *r;
    sh_ai_arg a[2];
    if (!ai || !(r = park(ai, h))) return action(L, 0);
    a[0] = arg_i(0); a[1] = arg_i(SH_AI_IDLETURN_COMBAT);
    if (run(ai, SH_AI_EV_IDLE, a, 2, NULL)) {
        end_pursuit(ai, r);
        r->held_turn = 0;
        r->move.state = SH_AI_MOVE_NONE;
        r->has_dest = 0;
        return action(L, 1);
    }
    return action(L, 0);
}

/* ai:move_done() -> done, failed */
static int l_move_done(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai = self_ai(L, "move_done", &h);
    ai_rec *r;
    int st, status;
    if (!ai || !(r = rec_of(h))) { lua_pushnil(L); return 1; }
    if (r->move.state == SH_AI_MOVE_NONE) { lua_pushboolean(L, 1); lua_pushboolean(L, 0); return 2; }
    status = g_engine->move_status(ai);
    st = sh_ai_move_step(&r->move, status < 0 ? 0 : status, g_engine->frame());
    if (st == SH_AI_MOVE_RUNNING && r->tolerance > 0 && r->has_dest) {
        float at[3];
        if (g_engine->origin(ai, at)) {
            double dx = at[0] - r->dest[0], dy = at[1] - r->dest[1];
            double dz = r->move_dimensions == 3 ? at[2] - r->dest[2] : 0;
            if (dx * dx + dy * dy + dz * dz <= (double)r->tolerance * r->tolerance)
                st = r->move.state = SH_AI_MOVE_ARRIVED;
        }
    }
    if (st != SH_AI_MOVE_RUNNING) end_pursuit(ai, r);
    lua_pushboolean(L, st != SH_AI_MOVE_RUNNING);
    lua_pushboolean(L, st == SH_AI_MOVE_FAILED);
    return 2;
}

/* face's options: { travel = inches }, how far a turn clip's root may step from where it starts. 0 when absent. */
static double face_travel(lua_State *L, int idx)
{
    double travel = 0;
    if (lua_isnoneornil(L, idx)) return 0;
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"face\" takes its options as a table, such as { travel = 40 }, got %s", luaL_typename(L, idx));
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        if (!k || strcmp(k, "travel"))
            sh_script_refuse(L, "\"face\" knows the option travel, not \"%s\"", k ? k : luaL_typename(L, -2));
        if (!lua_isnumber(L, -1) || (travel = lua_tonumber(L, -1)) < 0 || travel != travel || travel > 1e6)
            sh_script_refuse(L, "\"face\" needs travel as a distance in inches, 0 or more");
        lua_pop(L, 1);
    }
    return travel;
}

/* ai:face(target, [options]): an entity sets the focus (or, with travel, turns toward where it stands); a
 * position turns with a move to the demon's own origin so the engine picks a turn clip. The move tolerance is
 * the clip query's arrival radius (transitionQueryParms_t +0x6C, VK 0x1404FC0B0 / GL 0x1404FADE0); a turn in
 * place rejects a clip ending past 1.0 to 1.3 times max(1, radius) (VK 0x141AD9E90 / GL 0x141AF40E0), and
 * travel passes its inches as that radius (default 0.1). */
static int l_face(lua_State *L)
{
    sh_script_handle h = 0;
    float p[3];
    void *ai, *ent = NULL;
    ai_rec *r;
    int is_ent = is_entity(L, 2);
    double travel;
    if (!is_ent) check_vec(L, 2, "face", p);
    else sh_script_check_entity(L, 2, "face");
    travel = face_travel(L, 3);
    ai = self_ai(L, "face", &h);
    if (!ai) return action(L, 0);
    if (is_ent && !(ent = other_entity(L, 2, "face"))) return action(L, 0);
    if (ent && !focus_entity_ok(ai, ent)) { focus_refused(L, rec_of(h), ai, ent, "face"); return action(L, 0); }
    if (ent && travel > 0) {
        if (!g_engine->origin(ent, p)) return action(L, 0);
        ent = NULL;
    }
    if (!(r = park(ai, h))) return action(L, 0);
    if (ent) {
        sh_ai_arg a[4];
        a[0] = arg_e(ent); a[1] = arg_b(0); a[2] = arg_b(1); a[3] = arg_i(SH_AI_AIMPOINT_CENTER);
        if (run(ai, SH_AI_EV_SET_FOCUS, a, 4, NULL)) {
            r->facing = 1;
            r->face_ent = g_engine->handle_of(ent);
            return action(L, 1);
        }
    } else {
        float at[3], dir[3];
        double len;
        sh_ai_arg a[5];
        if (!g_engine->origin(ai, at)) return action(L, 0);
        dir[0] = p[0] - at[0]; dir[1] = p[1] - at[1]; dir[2] = 0;
        len = sqrt((double)dir[0] * dir[0] + (double)dir[1] * dir[1]);
        if (len < 1e-3) return action(L, 0);
        dir[0] = (float)(dir[0] / len); dir[1] = (float)(dir[1] / len);
        a[0] = arg_v(at); a[1] = arg_i(SH_AI_ARRIVAL_STOP); a[2] = arg_f(travel > 0.1 ? (float)travel : 0.1f);
        a[3] = arg_b(1); a[4] = arg_v(dir);
        if (run(ai, SH_AI_EV_MOVE_TO_POINT, a, 5, NULL)) {
            end_pursuit(ai, r);
            r->held_turn = 0;
            sh_ai_move_issue(&r->move, g_engine->frame());
            r->has_dest = 1;
            memcpy(r->dest, at, sizeof at);
            r->tolerance = 0;
            r->facing = 2;
            memcpy(r->face_pos, p, sizeof p);
            return action(L, 1);
        }
    }
    return action(L, 0);
}

/* ai:turn_done() -> the demon faces its last face() target within AI_TURN_DONE_DEG degrees (true when no face
 * order stands; nil while the target is gone). Computed from the facing, as 2016's turn has no completion flag. */
static int l_turn_done(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai = self_ai(L, "turn_done", &h);
    float degrees = AI_TURN_DONE_DEG;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        degrees = opt_num_field(L, 2, "degrees", degrees, "turn_done", 0, 180);
    }
    ai_rec *r;
    float at[3], to[3], yaw;
    if (!ai || !(r = rec_of(h))) { lua_pushnil(L); return 1; }
    if (!r->facing) { lua_pushboolean(L, 1); return 1; }
    if (r->facing == 1) {
        void *t = g_engine->entity(r->face_ent);
        if (!t || !g_engine->origin(t, to)) { lua_pushnil(L); return 1; }
    } else {
        memcpy(to, r->face_pos, sizeof to);
    }
    if (!g_engine->origin(ai, at) || !g_engine->yaw(ai, &yaw)) { lua_pushnil(L); return 1; }
    lua_pushboolean(L, fabsf(sh_ai_angle_to(at, yaw, to)) <= degrees);
    return 1;
}

/* ai:aim_at(e) aims the weapon at an entity; ai:aim_at(nil) stops aiming. */
static int l_aim_at(lua_State *L)
{
    sh_script_handle h = 0;
    ai_rec *r;
    void *ai, *ent = NULL;
    if (!lua_isnoneornil(L, 2)) sh_script_check_entity(L, 2, "aim_at");
    ai = self_ai(L, "aim_at", &h);
    if (!ai) return action(L, 0);
    if (!lua_isnoneornil(L, 2) && !(ent = other_entity(L, 2, "aim_at"))) return action(L, 0);
    if (ent && !sh_script_api_can_reference(ai, ent)) return action(L, 0);
    if (!(r = park(ai, h))) return action(L, 0);
    if (ent && !focus_entity_ok(ai, ent)) { focus_refused(L, r, ai, ent, "aim_at"); (void)run(ai, SH_AI_EV_CLEAR_AIM_FOCUS, NULL, 0, NULL); return action(L, 0); }
    if (ent) {   /* the focus guard: focus_entity_ok */
        sh_ai_arg a[4];
        a[0] = arg_e(ent); a[1] = arg_b(1); a[2] = arg_b(1); a[3] = arg_i(SH_AI_AIMPOINT_CENTER);
        return action(L, run(ai, SH_AI_EV_SET_FOCUS, a, 4, NULL));
    } else {
        return action(L, run(ai, SH_AI_EV_CLEAR_AIM_FOCUS, NULL, 0, NULL));
    }
}

/* ai:set_enemy([e]): e, or with no argument the closest player. */
static int l_set_enemy(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai, *ent = NULL;
    sh_ai_arg a[2];
    int lock = 1, clear = 0, player = SH_AI_PLAYER_CLOSEST;
    ai_rec *r;
    if (!lua_isnoneornil(L, 2)) sh_script_check_entity(L, 2, "set_enemy");
    if (!lua_isnoneornil(L, 3)) {
        lua_Integer policy;
        luaL_checktype(L, 3, LUA_TTABLE);
        lua_getfield(L, 3, "lock");
        if (!lua_isnil(L, -1)) { luaL_checktype(L, -1, LUA_TBOOLEAN); lock = lua_toboolean(L, -1); }
        lua_pop(L, 1);
        lua_getfield(L, 3, "player");
        clear = opt_bool_field(L, 3, "clear");
        if (clear && (!lua_isnoneornil(L, 2) || !lua_isnil(L, -1)))
            return sh_script_refuse(L, "set_enemy cannot clear and select a target together");
        policy = luaL_optinteger(L, -1, player);
        if (policy < 0 || policy > 3) return sh_script_refuse(L, "set_enemy needs a player selection from 0 to 3");
        player = (int)policy;
        lua_pop(L, 1);
    }
    ai = self_ai(L, "set_enemy", &h);
    if (!ai) return action(L, 0);
    if (!lua_isnoneornil(L, 2) && !(ent = other_entity(L, 2, "set_enemy"))) return action(L, 0);
    if (ent && !sh_script_api_can_reference(ai, ent)) return action(L, 0);
    if (!(r = park(ai, h))) return action(L, 0);
    if (clear) {
        if (!g_engine->clear_enemy || !g_engine->clear_enemy(ai)) return action(L, 0);
        end_pursuit(ai, r);
        if (g_engine->clear_move && (r->has_dest || r->facing || r->move.state != SH_AI_MOVE_NONE))
            g_engine->clear_move(ai);
        r->move.state = SH_AI_MOVE_NONE;
        r->has_dest = r->facing = 0;
        r->face_ent = 0;
        run(ai, SH_AI_EV_CLEAR_AIM_FOCUS, NULL, 0, NULL);
        run(ai, SH_AI_EV_CLEAR_LOOK_FOCUS, NULL, 0, NULL);
        return action(L, 1);
    }
    if (ent) {
        a[0] = arg_e(ent); a[1] = arg_b(lock);
        return action(L, run(ai, SH_AI_EV_SET_ENEMY, a, 2, NULL));
    } else {
        a[0] = arg_i(player);
        return action(L, run(ai, SH_AI_EV_SET_PLAYER_ENEMY, a, 1, NULL));
    }
}

/* The conductor writes these on both placement and logic-node spawns and
 * again on the stagger wires (13954591 VK 724500 / GL 723b50). */
static int l_stagger_policy(lua_State *L)
{
    const uint8_t *ai = self_ai(L, "stagger_policy", NULL);
    float fraction;
    int enabled;
    if (!ai) { lua_pushnil(L); return 1; }
    __try {
        enabled = ai[0xc2b0];
        memcpy(&fraction, ai + 0xc2b4, sizeof fraction);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
                EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        lua_pushnil(L);
        return 1;
    }
    /* A boolean first return would select the action stale rule (false). */
    lua_pushnumber(L, fraction);
    lua_pushboolean(L, enabled);
    return 2;
}

/* OnlyDieFromGK is the conductor's ignoreDeathblowDamageType mask
 * (VK 724500 / GL 723b50), including actors without a placed tile. */
static int l_combat_mods(lua_State *L)
{
    const uint8_t *ai = self_ai(L, "combat_mods", NULL);
    uint32_t mask;
    float scale, global;
    if (!ai) { lua_pushnil(L); return 1; }
    __try {
        scale = sh_ai_damage_scale(ai, &global);
        memcpy(&mask, ai + 0xbeac, sizeof mask);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
                EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushnumber(L, scale);
    lua_pushnumber(L, global);
    lua_pushboolean(L, mask == 0xffffefffu);
    return 3;
}

/* ai:enemy() -> entity or nil */
static int l_enemy(lua_State *L)
{
    void *ai = self_ai(L, "enemy", NULL), *e;
    if (!ai || !(e = g_engine->enemy(ai))) { lua_pushnil(L); return 1; }
    sh_script_push_entity(L, g_engine->handle_of(e));
    return 1;
}

#define AI_SIGHT_RAISE 40.0f   /* can_see and find_position aim this far above the target's origin */

/* The world-trace half of can_see and find_position: from `from` (or the
 * demon's eye) to AI_SIGHT_RAISE above the target's origin. 1 clear, 0
 * blocked, -1 the engine cannot say. */
static int sight_to(void *ai, const float *from, void *target, const float target_at[3], float raise)
{
    float eye[3], to[3];
    if (!g_engine->sight) return -1;
    if (!from) {
        if (!g_engine->eye || !g_engine->eye(ai, eye)) return -1;
        from = eye;
    }
    to[0] = target_at[0]; to[1] = target_at[1]; to[2] = target_at[2] + raise;
    return g_engine->sight(ai, from, to, target);
}

/* ai:can_see(e) -> the perception saw e within the last second and no world geometry blocks the eyes' view */
static int l_can_see(lua_State *L)
{
    void *ai, *e;
    double v = 0;
    float at[3];
    int s;
    float raise = AI_SIGHT_RAISE;
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        raise = opt_num_field(L, 3, "raise", raise, "can_see", -AI_ANY, AI_ANY);
    }
    sh_script_check_entity(L, 2, "can_see");
    ai = self_ai(L, "can_see", NULL);
    if (!ai) { lua_pushnil(L); return 1; }
    e = other_entity(L, 2, "can_see");
    if (!e || !g_engine->origin(e, at)) { lua_pushboolean(L, 0); return 1; }
    {
        sh_ai_arg a = arg_e(e);
        if (!run(ai, SH_AI_EV_IS_ENTITY_VISIBLE, &a, 1, &v)) { lua_pushnil(L); return 1; }
    }
    if (v == 0) { lua_pushboolean(L, 0); return 1; }
    s = sight_to(ai, NULL, e, at, raise);
    if (s < 0) { lua_pushnil(L); return 1; }
    lua_pushboolean(L, s == 1);
    return 1;
}

/* ai:angle_to(target) -> degrees from the demon's facing, -180..180, + to its left */
static int l_angle_to(lua_State *L)
{
    float at[3], to[3], yaw;
    void *ai;
    check_target(L, 2, "angle_to");
    ai = self_ai(L, "angle_to", NULL);
    if (!ai) { lua_pushnil(L); return 1; }
    if (!target_point(L, 2, "angle_to", to, NULL) || !g_engine->origin(ai, at) || !g_engine->yaw(ai, &yaw)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushnumber(L, sh_ai_angle_to(at, yaw, to));
    return 1;
}

/* ai:aware() -> the demon is aware of its enemy */
static int l_aware(lua_State *L)
{
    void *ai = self_ai(L, "aware", NULL);
    double v = 0;
    if (!ai || !run(ai, SH_AI_EV_HAS_AWARENESS_OF_ENEMY, NULL, 0, &v)) { lua_pushnil(L); return 1; }
    lua_pushboolean(L, v != 0);
    return 1;
}

/* ai:awareness([e]) -> "unaware" | "lost" | "suspected" | "confirmed" of e
 * (its enemy when e is omitted); nil when there is no one to be aware of. */
static int l_awareness(lua_State *L)
{
    void *ai, *e;
    const char *name;
    if (!lua_isnoneornil(L, 2)) sh_script_check_entity(L, 2, "awareness");
    ai = self_ai(L, "awareness", NULL);
    if (!ai) { lua_pushnil(L); return 1; }
    e = lua_isnoneornil(L, 2) ? g_engine->enemy(ai) : other_entity(L, 2, "awareness");
    if (!e || !(name = sh_ai_awareness_name(g_engine->awareness(ai, e)))) { lua_pushnil(L); return 1; }
    lua_pushstring(L, name);
    return 1;
}

/* The path query for `goal` under key slot `n` of the demon's record. */
static int path_of(void *ai, sh_script_handle h, const float goal[3], int n, float *len)
{
    ai_rec *r = rec_of(h);
    int key;
    if (!r) return -1;
    key = 0x50000000 | ((rec_index(r) & 0xFFF) << 14) | (n % SH_AI_KEY_SPAN);
    return g_engine->path(ai, goal, key, len);
}

static unsigned g_path_sequence;
#define AI_NATIVE_PATH_RESULTS 32

/* The native queue consumes a completed result. Predicates asking for the same path in one
 * game update share that observation; concurrent destinations keep distinct native requests. */
static ai_path_read *read_script_path(void *ai, sh_script_handle actor, sh_script_handle target,
                                      const float goal[3], int with_points)
{
    ai_rec *r = rec_of(actor);
    ai_path_read *q = NULL, *oldest = NULL;
    uint32_t frame = g_engine->frame();
    if (!r) return NULL;
    if (r->path_frame != frame) {
        r->path_frame = frame;
        r->path_round++;
        for (int i = 0; i < r->path_count; i++) {
            free(r->paths[i].points);
            r->paths[i].points = NULL;
        }
    }
    for (int i = 0; i < r->path_count; i++) {
        ai_path_read *item = &r->paths[i];
        int same_goal = goal[0] == item->goal[0] && goal[1] == item->goal[1] && goal[2] == item->goal[2];
        if (item->with_points == with_points && item->target == target && (target || same_goal)) {
            if (item->round == r->path_round && same_goal) return item;
            q = item;
            break;
        }
        if (!oldest || r->path_round - item->round > r->path_round - oldest->round) oldest = item;
    }
    if (!q) {
        /* Keep active queries across updates, including when their evaluation order changes.
         * DOOM can retain 32 completed jobs for callers that poll less often. */
        if (oldest && r->path_round - oldest->round > 1 && (oldest->status != 1 || r->path_count >= AI_NATIVE_PATH_RESULTS)) {
            q = oldest;
        } else {
            if (r->path_count == SH_AI_KEY_SPAN) return NULL;
            if (r->path_count == r->path_cap) {
                int cap = r->path_cap ? r->path_cap * 2 : 4;
                ai_path_read *rows = (ai_path_read *)realloc(r->paths, cap * sizeof *rows);
                if (!rows) return NULL;
                r->paths = rows;
                r->path_cap = cap;
            }
            q = &r->paths[r->path_count++];
            memset(q, 0, sizeof *q);
        }
        q->target = target;
        q->with_points = with_points;
        q->key = (int)(0x60000000u | (++g_path_sequence & 0x0fffffffu));
    }
    free(q->points);
    q->points = NULL;
    q->count = 0;
    q->length = 0;
    q->round = r->path_round;
    memcpy(q->goal, goal, sizeof q->goal);
    q->status = with_points ? g_engine->path_points(ai, goal, q->key, &q->points, &q->count, &q->length)
                            : g_engine->path(ai, goal, q->key, &q->length);
    return q;
}

static sh_script_handle path_target(lua_State *L, const char *call)
{
    return is_entity(L, 2) ? (sh_script_handle)sh_script_check_entity(L, 2, call) : 0;
}

/* ai:path_length(pos) -> inches along the route, or nil and the native query status. */
static int l_path_length(lua_State *L)
{
    sh_script_handle h = 0;
    float goal[3];
    ai_path_read *q;
    void *ai;
    int st;
    check_target(L, 2, "path_length");
    ai = self_ai(L, "path_length", &h);
    if (!ai) { lua_pushnil(L); return 1; }
    if (!target_point(L, 2, "path_length", goal, NULL)) { lua_pushnil(L); lua_pushstring(L, "no path"); return 2; }
    q = read_script_path(ai, h, path_target(L, "path_length"), goal, 0);
    st = q ? q->status : -1;
    if (st == 0) { lua_pushnumber(L, q->length); return 1; }
    lua_pushnil(L);
    lua_pushstring(L, st == 1 ? "searching" : st == 2 ? "no path" : "unavailable");
    return 2;
}

/* ai:can_reach(pos) -> true, false, or nil while the engine is searching */
static int l_can_reach(lua_State *L)
{
    sh_script_handle h = 0;
    float goal[3];
    ai_path_read *q;
    void *ai;
    int st;
    check_target(L, 2, "can_reach");
    ai = self_ai(L, "can_reach", &h);
    if (!ai) { lua_pushnil(L); return 1; }
    if (!target_point(L, 2, "can_reach", goal, NULL)) { lua_pushboolean(L, 0); return 1; }
    q = read_script_path(ai, h, path_target(L, "can_reach"), goal, 0);
    st = q ? q->status : -1;
    if (st == 1) lua_pushnil(L);
    else lua_pushboolean(L, st == 0);
    return 1;
}

/* ai:find_position(parms) -> pos, or nil, "searching" | "none". Scores `count` points on a circle of radius
 * `ideal` around the target (default its enemy) by |distance - ideal| + path length * path_weight, keeping
 * those that see the target (unless visible is false) and have a path no longer than max_path. */
static int l_find_position(lua_State *L)
{
    sh_script_handle h = 0;
    float center[3], at[3], (*ring)[3], best[3];
    float mn, mx, ideal, weight, max_path, best_score = 0, head = 64.0f, raise;
    int count, i, have = 0, searching = 0, has_target, visible;
    void *ai, *target = NULL;
    if (!lua_isnoneornil(L, 2) && lua_type(L, 2) != LUA_TTABLE)
        sh_script_refuse(L, "\"find_position\" takes a table of settings, as { ideal = 400 }, got %s", luaL_typename(L, 2));
    if (lua_isnoneornil(L, 2)) { lua_settop(L, 1); lua_newtable(L); }
    raise = opt_num_field(L, 2, "raise", AI_SIGHT_RAISE, "find_position", -AI_ANY, AI_ANY);
    mn = opt_num_field(L, 2, "min", 0, "find_position", 0, AI_ANY);
    mx = opt_num_field(L, 2, "max", 2048, "find_position", 0, AI_ANY);
    if (mx < mn) sh_script_refuse(L, "\"find_position\": max must not be less than min");
    ideal = opt_num_field(L, 2, "ideal", (mn + mx) / 2, "find_position", mn, mx);
    count = (int)opt_num_field(L, 2, "count", 8, "find_position", 2, 2147483520.0f);
    weight = opt_num_field(L, 2, "path_weight", 0.5f, "find_position", 0, AI_ANY);
    max_path = opt_num_field(L, 2, "max_path", 0, "find_position", 0, AI_ANY);
    lua_getfield(L, 2, "visible");
    visible = lua_isnil(L, -1) ? 1 : lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 2, "target");
    has_target = !lua_isnil(L, -1);
    if (has_target && !is_entity(L, -1) && lua_type(L, -1) != LUA_TTABLE)
        sh_script_refuse(L, "\"find_position\": target must be an entity or a position");
    if (has_target && lua_type(L, -1) == LUA_TTABLE) check_vec(L, lua_gettop(L), "find_position", center);
    ai = self_ai(L, "find_position", &h);
    if (!ai) { lua_pushnil(L); return 1; }
    if (has_target && is_entity(L, -1)) {
        if (!target_point(L, lua_gettop(L), "find_position", center, &target)) { lua_pushnil(L); lua_pushstring(L, "none"); return 2; }
    } else if (!has_target) {
        target = g_engine->enemy(ai);
        if (!target || !g_engine->origin(target, center)) { lua_pushnil(L); lua_pushstring(L, "none"); return 2; }
    }
    if (!g_engine->origin(ai, at)) { lua_pushnil(L); return 1; }
    {
        float eye[3];
        if (g_engine->eye && g_engine->eye(ai, eye) && eye[2] > at[2]) head = eye[2] - at[2];
    }
    head = opt_num_field(L, 2, "eye_height", head, "find_position", 0, AI_ANY);
    /* the candidates, as many as asked, in memory the collector frees */
    ring = (float (*)[3])lua_newuserdatauv(L, (size_t)count * sizeof *ring, 0);
    sh_ai_ring(center, at, ideal, count, ring);
    for (i = 0; i < count; i++) {
        float len = 0, d, score;
        int st;
        if (visible) {
            float from[3];
            from[0] = ring[i][0]; from[1] = ring[i][1]; from[2] = ring[i][2] + head;
            if (sight_to(ai, from, target, center, raise) != 1) continue;   /* no line of sight from there */
        }
        st = path_of(ai, h, ring[i], 1 + i, &len);
        if (st == 1) { searching = 1; continue; }
        if (st != 0 || (max_path > 0 && len > max_path)) continue;
        d = ideal;   /* every candidate is on the ideal circle */
        score = sh_ai_position_score(d, ideal, len, weight);
        if (!have || score < best_score) { have = 1; best_score = score; memcpy(best, ring[i], sizeof best); }
    }
    if (have) { push_vec(L, best); return 1; }
    lua_pushnil(L);
    lua_pushstring(L, searching ? "searching" : "none");
    return 2;
}

/* ---- the weapon: which hand, which item
 *
 * The game's fire control runs only while the hand named by weaponSlot in the aibehavior decl (default right)
 * holds a weapon, and equip puts an item in the hand its decl's equipSlot names. So trigger, trigger_pulled
 * and weapon_ready act on the named hand's weapon, else the weapon hand. */

static const char *hand_name(int hand)
{
    return hand == SH_AI_HAND_LEFT ? "left" : hand == SH_AI_HAND_RIGHT ? "right" : NULL;
}

/* An optional hand at `idx`: 0 (the demon's weapon hand) when absent. */
static int check_hand(lua_State *L, int idx, const char *call)
{
    const char *s;
    if (lua_isnoneornil(L, idx)) return 0;
    s = lua_type(L, idx) == LUA_TSTRING ? lua_tostring(L, idx) : NULL;
    if (s && !strcmp(s, "left")) return SH_AI_HAND_LEFT;
    if (s && !strcmp(s, "right")) return SH_AI_HAND_RIGHT;
    return sh_script_refuse(L, "\"%s\" needs the hand as \"left\" or \"right\" (or nothing for the demon's weapon "
                            "hand), got %s", call, s ? s : luaL_typename(L, idx));
}

/* The hand a call acts on: `hand`, or the demon's weapon hand; 0 when that
 * is not a hand the game has a trigger for. */
static int hand_of(void *ai, int hand)
{
    if (!hand && g_engine->weapon_hand) hand = g_engine->weapon_hand(ai);
    return hand == SH_AI_HAND_LEFT || hand == SH_AI_HAND_RIGHT ? hand : 0;
}

/* ai:trigger(on, [hand]) pulls (true) or releases (false) the trigger of the weapon in `hand`. */
static int l_trigger(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    int on, hand;
    luaL_checkany(L, 2);
    on = lua_toboolean(L, 2);
    hand = check_hand(L, 3, "trigger");
    ai = self_ai(L, "trigger", &h);
    if (!ai) return action(L, 0);
    if (!(hand = hand_of(ai, hand)))
        return sh_script_refuse(L, "\"trigger\": this demon's weapon hand (weaponSlot in its aibehavior decl) is "
                                "not a hand; name the hand, \"left\" or \"right\"");
    if (!park(ai, h)) return action(L, 0);
    if (hand == SH_AI_HAND_LEFT) return action(L, run(ai, on ? SH_AI_EV_PULL_TRIGGER_LEFT : SH_AI_EV_RELEASE_TRIGGER_LEFT, NULL, 0, NULL));
    else return action(L, run(ai, on ? SH_AI_EV_PULL_TRIGGER : SH_AI_EV_RELEASE_TRIGGER, NULL, 0, NULL));
}

/* ai:trigger_pulled([hand]) -> the trigger of the weapon in `hand` is held
 * (a burst running); nil when that hand holds no weapon */
static int l_trigger_pulled(lua_State *L)
{
    int hand = check_hand(L, 2, "trigger_pulled");
    void *ai = self_ai(L, "trigger_pulled", NULL);
    int st;
    if (g_engine && !g_engine->trigger_state)
        sh_script_refuse(L, "\"trigger_pulled\" is not available in this session (Snapmap+ could not find the game "
                         "function it needs; see the backend log)");
    if (!ai || !(hand = hand_of(ai, hand))) { lua_pushnil(L); return 1; }
    st = g_engine->trigger_state(ai, hand);
    if (st < 0) { lua_pushnil(L); return 1; }
    lua_pushboolean(L, st == 1);
    return 1;
}

/* The mod's own name of a decl: "mods/<salt>/x" as "x". */
static const char *own_name(lua_State *L, const char *full)
{
    const char *salt = sh_script_salt(L);
    size_t n = salt ? strlen(salt) : 0;
    if (n && !_strnicmp(full, "mods/", 5) && !_strnicmp(full + 5, salt, n) && full[5 + n] == '/' && full[6 + n])
        return full + 6 + n;
    return full;
}

/* ai:equip(item) -> the hand it went to. `item` is the decl of an inventory
 * item the demon carries (as its entityDef's startingInventory names it), or
 * its inventory index (0 first). */
static int l_equip(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    lua_Integer idx = -1;
    const char *want = NULL;
    char decl[512];
    int hand = -1, weapon_hand, r, i;
    sh_ai_arg a;
    ai_rec *rec;
    decl[0] = 0;
    if (lua_isinteger(L, 2)) {
        if ((idx = lua_tointeger(L, 2)) < 0 || idx > INT_MAX)
            sh_script_refuse(L, "\"equip\" needs an inventory index of 0 or more, got %s", lua_tostring(L, 2));
    } else if (lua_type(L, 2) == LUA_TSTRING && lua_rawlen(L, 2)) {
        want = lua_tostring(L, 2);
    } else {
        sh_script_refuse(L, "\"equip\" needs the item (its decl name, as the demon's startingInventory names it, or "
                         "its inventory index), got %s", lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    }
    ai = self_ai(L, "equip", &h);
    if (!ai) return action(L, 0);
    if (g_engine->item) {
        if (want) {
            luaL_Buffer have;
            int n = 0;
            luaL_buffinit(L, &have);
            for (i = 0; (r = g_engine->item(ai, i, decl, sizeof decl, &hand)) == 1; i++) {
                const char *mine = own_name(L, decl);
                if (!_stricmp(decl, want) || !_stricmp(mine, want)) { idx = i; break; }
                if (n++) luaL_addstring(&have, ", ");
                luaL_addstring(&have, mine);
            }
            if (idx < 0) {
                luaL_pushresult(&have);
                if (r < 0) return action(L, 0);
                return sh_script_refuse(L, "\"equip\": this demon carries no \"%s\" (it carries: %s)", want,
                                        n ? lua_tostring(L, -1) : "nothing");
            }
        } else if ((r = g_engine->item(ai, (int)idx, decl, sizeof decl, &hand)) == 0) {
            return sh_script_refuse(L, "\"equip\": this demon has no inventory item %d", (int)idx);
        } else if (r < 0) hand = -1;
    } else if (want) {
        return sh_script_refuse(L, "\"equip\" by name is not available in this session (Snapmap+ could not find the "
                                "game's inventory function; see the backend log); give the inventory index");
    }
    if (!park(ai, h)) return action(L, 0);
    a = arg_i((int)idx);
    if (!run(ai, SH_AI_EV_EQUIP_ITEM, &a, 1, NULL)) return action(L, 0);
    /* The fire control fires nothing unless the weapon hand holds a weapon. */
    weapon_hand = g_engine->weapon_hand ? g_engine->weapon_hand(ai) : -1;
    if (hand_name(hand) && weapon_hand >= 0 && weapon_hand != hand && (rec = rec_of(h)) != NULL &&
        !(rec->hand_noted & (1u << hand))) {
        char line[768];
        rec->hand_noted |= 1u << hand;
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "\"equip\": %s goes in the demon's %s hand, but the game fires a demon's weapons only while the "
                    "hand its aibehavior decl names in weaponSlot holds one (now %s); set weaponSlot = \"%s\" in that "
                    "decl, or the demon never fires.", own_name(L, decl), hand_name(hand),
                    weapon_hand == SH_AI_HAND_LEFT ? "the left hand" : weapon_hand == SH_AI_HAND_RIGHT ? "the right hand"
                                                                                                 : "no hand",
                    hand == SH_AI_HAND_LEFT ? "EQUIP_LEFT_HAND" : "EQUIP_RIGHT_HAND");
        shs_log(shs_mod_of(L), line);
    }
    lua_pushboolean(L, 1);
    if (hand_name(hand)) lua_pushstring(L, hand_name(hand)); else lua_pushnil(L);
    return 2;
}

static const char *check_tag(lua_State *L, int idx, const char *call, const char *what)
{
    size_t n = 0;
    const char *s = lua_type(L, idx) == LUA_TSTRING ? lua_tolstring(L, idx, &n) : NULL;
    size_t i;
    if (!s || !n) sh_script_refuse(L, "\"%s\" needs %s", call, what);
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') ||
              s[i] == '_' || s[i] == '/' || s[i] == '.'))
            sh_script_refuse(L, "\"%s\": \"%s\" is not a usable name (letters, digits, _ / and . only)", call, s);
    return s;
}

/* ai:laser(tag, on) asks the laser targeter's lasers at `tag` to show or hide. */
static int l_laser(lua_State *L)
{
    sh_script_handle h = 0;
    const char *tag = check_tag(L, 2, "laser", "a laser tag");
    int on;
    void *ai;
    sh_ai_arg a[2];
    luaL_checkany(L, 3);
    on = lua_toboolean(L, 3);
    ai = self_ai(L, "laser", &h);
    if (!ai || !park(ai, h)) return action(L, 0);
    a[0] = arg_b(on); a[1] = arg_s('s', tag);
    return action(L, run(ai, SH_AI_EV_SET_LASER_STATE, a, 2, NULL));
}

/* ai:laser_state(tag, on): the frame-command form of the same request
 * (ae_setLaserState), as the attack clips send it. */
static int l_laser_state(lua_State *L)
{
    sh_script_handle h = 0;
    const char *tag = check_tag(L, 2, "laser_state", "a laser tag");
    int on;
    void *ai;
    sh_ai_arg a[3];
    luaL_checkany(L, 3);
    on = lua_toboolean(L, 3);
    ai = self_ai(L, "laser_state", &h);
    if (!ai || !park(ai, h)) return action(L, 0);
    a[0] = arg_anim(); a[1] = arg_b(on); a[2] = arg_s('s', tag);
    return action(L, run(ai, SH_AI_EV_AE_SET_LASER_STATE, a, 3, NULL));
}

/* ai:laser_sweep(name) starts the named sweep of the demon's laser targeter decl. */
static int l_laser_sweep(lua_State *L)
{
    sh_script_handle h = 0;
    const char *name = check_tag(L, 2, "laser_sweep", "a sweep name");
    void *ai = self_ai(L, "laser_sweep", &h);
    sh_ai_arg a[2];
    if (!ai || !park(ai, h)) return action(L, 0);
    a[0] = arg_anim(); a[1] = arg_s('s', name);
    return action(L, run(ai, SH_AI_EV_START_LASER_SWEEP, a, 2, NULL));
}

/* ai:focus_tag(tag) aims from the named tag; ai:focus_tag(nil) goes back to the default. */
static int l_focus_tag(lua_State *L)
{
    sh_script_handle h = 0;
    const char *tag = lua_isnoneornil(L, 2) ? NULL : check_tag(L, 2, "focus_tag", "a tag name");
    void *ai = self_ai(L, "focus_tag", &h);
    const sh_script_engine *ce = sh_script_api_engine();
    sh_ai_arg a[3];
    float pos[3];
    if (!ai) return action(L, 0);
    /* The engine focuses on md6Def tags only; a joint name or a misspelling
     * would leave the demon aiming nowhere with a console warning. */
    if (tag && ce && ce->tag && ce->tag(ai, tag, pos, NULL) == 0)
        return sh_script_refuse(L, "\"focus_tag\": \"%s\" is not a tag of this demon's md6Def (the game aims only at "
                                "tags, not joints)", tag);
    if (!park(ai, h)) return action(L, 0);
    a[0] = arg_anim(); a[1] = arg_i(SH_AI_FOCI_AIM);
    if (tag) { a[2] = arg_s('s', tag); return action(L, run(ai, SH_AI_EV_SET_FOCUS_TAG, a, 3, NULL)); }
    else return action(L, run(ai, SH_AI_EV_CLEAR_FOCUS_TAG, a, 2, NULL));
}

static void actor_gone(sh_script_handle h, uint32_t spawn_id)
{
    for (int i = 0; i < g_nrecs; i++)
        if (g_recs[i]->handle == h) { drop_actor_paths(g_recs[i]); break; }
#ifndef SH_SCRIPT_PURE
    if (spawn_id != SH_SCRIPT_SPAWN_ID_NONE) sh_ai_wound_meshes_remove(spawn_id);
#endif
    sh_wound_count_gone(spawn_id);
    if (spawn_id != SH_SCRIPT_SPAWN_ID_NONE) {
        sh_ai_remove_wound_effects(spawn_id);
        sh_wound_sphere_remove(spawn_id);
    }
}

/* Test the same world line as an animation, up to a world point or actor's feet. */
static int l_clear_walk_line(lua_State *L)
{
    float from[3], to[3];
    void *ai;
    check_target(L, 2, "clear_walk_line");
    ai = self_ai(L, "clear_walk_line", NULL);
    if (!ai || !g_engine->origin(ai, from) || !target_point(L, 2, "clear_walk_line", to, NULL)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushboolean(L, sh_ai_nav_line(g_engine, ai, from, to));
    return 1;
}

/* ------------------------------------------------ the brain's calls: Lua */

/* The engine operation `op` of the seam, or a plain refusal naming `call`
 * when this session's engine side lacks it. */
#define NEED_OP(L, op, call) \
    do { if (g_engine && !g_engine->op) sh_script_refuse(L, "\"%s\" is not available in this session (Snapmap+ could not find " \
                                             "the game function it needs; see the backend log)", call); } while (0)

/* ai:weapon_use(name): selects the entry of that name in the behaviour decl's weaponUseBehaviorList; true when
 * selected, false when the list has no such entry. */
static int l_weapon_use(lua_State *L)
{
    const char *name;
    void *ai;
    int st;
    if (lua_type(L, 2) != LUA_TSTRING) sh_script_refuse(L, "\"weapon_use\" needs the entry's name (a string)");
    name = lua_tostring(L, 2);
    NEED_OP(L, weapon_use, "weapon_use");
    ai = self_ai(L, "weapon_use", NULL);
    st = ai ? g_engine->weapon_use(ai, name) : 0;
    if (st < 0) sh_script_refuse(L, "\"weapon_use\" could not read this demon's behaviour");
    lua_pushboolean(L, st > 0);
    return 1;
}

/* ai:recoil(alpha): the weight of the weapon's recoil animation, 0 none .. 1 full */
static int l_recoil(lua_State *L)
{
    double a = sh_script_api_check_number(L, 2, "recoil", "the recoil weight");
    void *ai;
    if (a < 0 || a > 1) sh_script_refuse(L, "\"recoil\" needs a weight from 0 (no recoil) to 1 (full), got %g", a);
    NEED_OP(L, set_recoil, "recoil");
    ai = self_ai(L, "recoil", NULL);
    return action(L, ai && g_engine->set_recoil(ai, (float)a));
}

/* ai:weapon_ready([hand]) -> the weapon in `hand` may be fired again (its
 * wait between bursts has passed); nil when that hand holds no weapon */
static int l_weapon_ready(lua_State *L)
{
    void *ai;
    int st, hand = check_hand(L, 2, "weapon_ready");
    NEED_OP(L, weapon_ready, "weapon_ready");
    ai = self_ai(L, "weapon_ready", NULL);
    if (!ai || !(hand = hand_of(ai, hand)) || (st = g_engine->weapon_ready(ai, hand)) < 0) { lua_pushnil(L); return 1; }
    lua_pushboolean(L, st == 1);
    return 1;
}

/* ai:aim_point(pos) aims the weapon at a position; ai:aim_point(nil) stops aiming */
static int l_aim_point(lua_State *L)
{
    sh_script_handle h = 0;
    float p[3];
    int has = !lua_isnoneornil(L, 2);
    void *ai;
    if (has) check_vec(L, 2, "aim_point", p);
    NEED_OP(L, aim_point, "aim_point");
    ai = self_ai(L, "aim_point", &h);
    if (!ai || !park(ai, h)) return action(L, 0);
    return action(L, has ? g_engine->aim_point(ai, p) : run(ai, SH_AI_EV_CLEAR_AIM_FOCUS, NULL, 0, NULL));
}

/* ---- the engine's own fire control, aim focus and idle: the fire control pulls the trigger when the fire mode
 * asks and the fire check passes, holds it for a burst from the weapon decl's skillSettings, then releases it. */

/* ai:fire_mode(mode): sets the fire control's aiFireMode_t (by name, with or without AIFIREMODE_, or number)
 * with the setFireMode event; true when it ran. ai:fire_mode() reads the script-set and animation-set modes. */
static int l_fire_mode(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    int mode = -1, state = 0, anim = 0;
    sh_ai_arg a;
    if (lua_isnoneornil(L, 2)) {
        NEED_OP(L, fire_modes, "fire_mode");
        ai = self_ai(L, "fire_mode", NULL);
        if (!ai || g_engine->fire_modes(ai, &state, &anim) < 0) return action(L, 0);
        lua_pushboolean(L, 1);
        lua_pushstring(L, sh_ai_fire_mode_name(state) ? sh_ai_fire_mode_name(state) : "?");
        lua_pushstring(L, sh_ai_fire_mode_name(anim) ? sh_ai_fire_mode_name(anim) : "?");
        return 3;
    }
    if (lua_type(L, 2) == LUA_TSTRING) {
        mode = sh_ai_fire_mode_parse(lua_tostring(L, 2));
        if (mode < 0)
            sh_script_refuse(L, "\"fire_mode\" does not know the fire mode \"%s\" (the game's AIFIREMODE_ names: "
                             "HOLDFIRE, WEAPON_EXPLICIT_RELEASE, WEAPON, FIREWHENREADY, SPRAYWHENREADY)",
                             lua_tostring(L, 2));
    } else if (lua_isinteger(L, 2)) {
        lua_Integer v = lua_tointeger(L, 2);
        if (v < 0 || v >= SH_AI_FIREMODE_MAX)
            sh_script_refuse(L, "\"fire_mode\" needs a fire mode from 0 (HOLDFIRE) to 4 (SPRAYWHENREADY), got %s",
                             lua_tostring(L, 2));
        mode = (int)v;
    } else {
        sh_script_refuse(L, "\"fire_mode\" needs a fire mode name such as \"FIREWHENREADY\", got %s",
                         luaL_typename(L, 2));
    }
    ai = self_ai(L, "fire_mode", &h);
    if (!ai || !park(ai, h)) return action(L, 0);
    a = arg_i(mode);
    lua_pushboolean(L, run(ai, SH_AI_EV_SET_FIRE_MODE, &a, 1, NULL));
    return 1;
}

static int refuse_no_hand(lua_State *L, const char *call)
{
    return sh_script_refuse(L, "\"%s\": this demon's weapon hand (weaponSlot in its aibehavior decl) is not a hand; "
                            "name the hand, \"left\" or \"right\"", call);
}

/* ai:pull_trigger([check], [hand]): pulls the weapon's trigger through the fire control with the ae_aIPullTrigger
 * event; check = true runs CheckPullTrigger's fire gate first. The bare pullTrigger events skip the fire
 * control, so a WEAPON-mode demon releases without a shot. Answers whether the trigger is held (nil: no weapon). */
static int l_pull_trigger(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    int check = 0, hand, st = -1;
    if (!lua_isnoneornil(L, 2)) {
        if (lua_type(L, 2) != LUA_TBOOLEAN)
            sh_script_refuse(L, "\"pull_trigger\" needs true or false for whether the game's fire check must pass "
                             "first, got %s", luaL_typename(L, 2));
        check = lua_toboolean(L, 2);
    }
    hand = check_hand(L, 3, "pull_trigger");
    ai = self_ai(L, "pull_trigger", &h);
    if (!ai) { lua_pushnil(L); return 1; }
    if (!(hand = hand_of(ai, hand))) return refuse_no_hand(L, "pull_trigger");
    if (!park(ai, h)) { lua_pushnil(L); return 1; }
    {
        sh_ai_arg a[3];
        a[0] = arg_anim();
        /* the slot as the equip slot parser reads it: "left_hand" or "right_hand" (EQUIP_LEFT_HAND is refused) */
        a[1] = arg_s('s', hand == SH_AI_HAND_LEFT ? "left_hand" : "right_hand");
        a[2] = arg_b(check);
        run(ai, SH_AI_EV_AE_PULL_TRIGGER, a, 3, NULL);
    }
    if (g_engine->trigger_state) st = g_engine->trigger_state(ai, hand);
    if (st < 0) lua_pushnil(L); else lua_pushboolean(L, st == 1);
    return 1;
}

/* ai:release_trigger([hand]): the engine releases the trigger of the weapon in `hand`. */
static int l_release_trigger(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    int hand = check_hand(L, 2, "release_trigger");
    ai = self_ai(L, "release_trigger", &h);
    if (!ai) return action(L, 0);
    if (!(hand = hand_of(ai, hand))) return refuse_no_hand(L, "release_trigger");
    if (!park(ai, h)) return action(L, 0);
    return action(L, run(ai, hand == SH_AI_HAND_LEFT ? SH_AI_EV_RELEASE_TRIGGER_LEFT : SH_AI_EV_RELEASE_TRIGGER, NULL, 0, NULL));
}

/* ai:muzzle_on_target([test], [hand]) -> on_target, info. Runs the engine's muzzle test (a ray from the muzzle
 * tag against a sphere at the aim focus) with radius weight "pull" (default), "firing" or "plain"; info holds
 * the focus state it reads. on_target is nil when the test cannot be called in this session. */
static int l_muzzle_on_target(lua_State *L)
{
    static const char *const precision[3] = { "NORMAL", "PRECISE", "MAX" };
    void *ai;
    sh_ai_focus_state fs;
    int mode = SH_AI_MUZZLE_PULL, hand, on = -1;
    if (!lua_isnoneornil(L, 2)) {
        mode = lua_type(L, 2) == LUA_TSTRING ? sh_ai_muzzle_mode_parse(lua_tostring(L, 2)) : -1;
        if (mode < 0)
            sh_script_refuse(L, "\"muzzle_on_target\" needs the test as \"pull\", \"firing\" or \"plain\", got %s",
                             lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : luaL_typename(L, 2));
    }
    hand = check_hand(L, 3, "muzzle_on_target");
    NEED_OP(L, focus_state, "muzzle_on_target");
    ai = self_ai(L, "muzzle_on_target", NULL);
    memset(&fs, 0, sizeof fs);
    if (!ai || g_engine->focus_state(ai, &fs) < 0) { lua_pushnil(L); return 1; }
    hand = hand_of(ai, hand);
    if (g_engine->muzzle_test && hand) on = g_engine->muzzle_test(ai, hand, mode);
    if (on < 0) lua_pushnil(L); else lua_pushboolean(L, on == 1);
    lua_createtable(L, 0, 7);
    lua_pushboolean(L, fs.valid); lua_setfield(L, -2, "focus_valid");
    push_vec(L, fs.point); lua_setfield(L, -2, "point");
    lua_pushnumber(L, fs.radius); lua_setfield(L, -2, "radius");
    lua_pushstring(L, fs.precision >= 0 && fs.precision < 3 ? precision[fs.precision] : "?");
    lua_setfield(L, -2, "precision");
    if (fs.require_muzzle >= 0) { lua_pushboolean(L, fs.require_muzzle); lua_setfield(L, -2, "require_muzzle"); }
    lua_pushboolean(L, fs.tracking); lua_setfield(L, -2, "tracking");
    lua_pushboolean(L, fs.body_rotation); lua_setfield(L, -2, "body_rotation");
    return 2;
}

/* ai:focus(target, [aim_point]): sets the aim focus the fire gate needs (without one the muzzle test fails).
 * An entity is tracked at the named aimPoint_t (default CENTER); a position is a fixed aim point; nil clears
 * it. An entity failing focus_entity_ok clears the focus and answers false, else true. */
static int l_focus(lua_State *L)
{
    sh_script_handle h = 0;
    float p[3];
    void *ai, *ent = NULL;
    ai_rec *r;
    int kind = 0, aim = SH_AI_AIMPOINT_CENTER;
    if (!lua_isnoneornil(L, 3)) {
        const char *n;
        int i;
        if (lua_type(L, 3) != LUA_TSTRING)
            sh_script_refuse(L, "\"focus\" needs an aim point name, as \"BEST\", got %s", luaL_typename(L, 3));
        n = lua_tostring(L, 3);
        if (!_strnicmp(n, "AIMPOINT_", 9)) n += 9;
        for (aim = -1, i = 0; i < 13; i++) if (!_stricmp(n, SH_AI_AIMPOINT_NAMES[i])) aim = i;
        if (aim < 0) sh_script_refuse(L, "\"focus\" does not know the aim point \"%s\"", lua_tostring(L, 3));
    }
    if (!lua_isnoneornil(L, 2)) {
        if (is_entity(L, 2)) { sh_script_check_entity(L, 2, "focus"); kind = 1; }
        else if (lua_type(L, 2) == LUA_TTABLE) { check_vec(L, 2, "focus", p); kind = 2; }
        else sh_script_refuse(L, "\"focus\" needs an entity, a position or nil, got %s", luaL_typename(L, 2));
    }
    if (kind == 2) NEED_OP(L, aim_point, "focus");
    ai = self_ai(L, "focus", &h);
    if (!ai) return 0;
    if (kind == 1 && !(ent = other_entity(L, 2, "focus"))) return 0;
    if (kind == 1 && !sh_script_api_can_reference(ai, ent)) return action(L, 0);
    if (!(r = park(ai, h))) return 0;
    if (kind == 1 && !focus_entity_ok(ai, ent)) {
        focus_refused(L, r, ai, ent, "focus");
        run(ai, SH_AI_EV_CLEAR_AIM_FOCUS, NULL, 0, NULL);
        lua_pushboolean(L, 0);
        return 1;
    }
    if (kind == 1) {
        sh_ai_arg a[4];
        a[0] = arg_e(ent); a[1] = arg_b(1); a[2] = arg_b(1); a[3] = arg_i(aim);
        run(ai, SH_AI_EV_SET_FOCUS, a, 4, NULL);
    } else if (kind == 2) {
        g_engine->aim_point(ai, p);
    } else {
        run(ai, SH_AI_EV_CLEAR_AIM_FOCUS, NULL, 0, NULL);
    }
    lua_pushboolean(L, 1);
    return 1;
}

/* ai:hold([turn]): ends the pending move with ClearMove and orders the engine's idle with a turn type
 * ("RELAXED", "COMBAT" default, "INCOVER"), so the body turns toward the aim focus past the tracker's yaw
 * limit. The idle has no end (time -1): a timed idle of 0 expires at its first update and never turns. Answers
 * true when a turnParms entry for the type exists and body rotation is on, else false and which fails. */
static int l_hold(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    ai_rec *r;
    sh_ai_arg a[2];
    sh_ai_focus_state fs;
    sh_ai_step_state st;
    int turn = SH_AI_IDLETURN_COMBAT, ran, entry = -1, body = 1;
    if (!lua_isnoneornil(L, 2)) {
        if (lua_type(L, 2) == LUA_TSTRING) turn = sh_ai_idle_turn_parse(lua_tostring(L, 2));
        else turn = -1;
        if (turn < 0)
            sh_script_refuse(L, "\"hold\" needs the turn as \"RELAXED\", \"COMBAT\" or \"INCOVER\" (the game's "
                             "AIIDLETURN_ names), got %s",
                             lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : luaL_typename(L, 2));
    }
    ai = self_ai(L, "hold", &h);
    if (!ai || !(r = park(ai, h))) { lua_pushnil(L); return 1; }
    if (step_in_flight(ai, &st) && st.idle_turn == turn) {
        /* held with this turn type already and its turn in place is in flight: the order stands */
        ran = 1;
    } else {
        if (g_engine->clear_move) g_engine->clear_move(ai);
        a[0] = arg_i(-1); a[1] = arg_i(turn);
        ran = run(ai, SH_AI_EV_IDLE, a, 2, NULL);
    }
    if (ran) {
        end_pursuit(ai, r);
        r->held_turn = turn + 1;
        r->move.state = SH_AI_MOVE_NONE;
        r->has_dest = 0;
        r->facing = 0;
    }
    if (g_engine->idle_turn_entry) entry = g_engine->idle_turn_entry(ai, turn);
    if (g_engine->focus_state) {
        memset(&fs, 0, sizeof fs);
        if (g_engine->focus_state(ai, &fs) >= 0) body = fs.body_rotation != 0;
    }
    if (entry == 0 && !(r->turn_noted & (1u << turn))) {
        char line[512];
        r->turn_noted |= 1u << turn;
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "\"hold\": the demon's aibehavior decl has no turnParms entry for %s, so the game stands it "
                    "still but never turns it in place; add one (turnParms item[%d]) for it to turn.",
                    sh_ai_idle_turn_name(turn), turn);
        shs_log(shs_mod_of(L), line);
    }
    lua_pushboolean(L, ran && entry != 0 && body);
    if (ran && entry != 0 && body) return 1;
    lua_pushstring(L, !ran ? "the idle order did not run"
                           : entry == 0 ? "the demon's aibehavior decl has no turnParms entry for that turn"
                                        : "body rotation is off");
    return 2;
}

/* ai:tracking([on]) and ai:body_rotation([on]): the head and aim tracking switch (the aim point is valid only
 * while on) and the body rotation switch (turn in place needs it), via enableHeadTracking and
 * enableBodyRotation. With no argument they answer the switch. */
static int switch_call(lua_State *L, const char *call, int ev, int body)
{
    sh_script_handle h = 0;
    void *ai;
    sh_ai_focus_state fs;
    sh_ai_arg a;
    if (lua_isnoneornil(L, 2)) {
        NEED_OP(L, focus_state, call);
        ai = self_ai(L, call, NULL);
        memset(&fs, 0, sizeof fs);
        if (!ai || g_engine->focus_state(ai, &fs) < 0) { lua_pushnil(L); return 1; }
        lua_pushboolean(L, body ? fs.body_rotation : fs.tracking);
        return 1;
    }
    if (lua_type(L, 2) != LUA_TBOOLEAN)
        sh_script_refuse(L, "\"%s\" needs true or false, got %s", call, luaL_typename(L, 2));
    ai = self_ai(L, call, &h);
    if (!ai || !park(ai, h)) { lua_pushnil(L); return 1; }
    a = arg_b(lua_toboolean(L, 2));
    lua_pushboolean(L, run(ai, ev, &a, 1, NULL));
    return 1;
}
static int l_tracking(lua_State *L) { return switch_call(L, "tracking", SH_AI_EV_ENABLE_HEAD_TRACKING, 0); }
static int l_body_rotation(lua_State *L) { return switch_call(L, "body_rotation", SH_AI_EV_ENABLE_BODY_ROTATION, 1); }

/* ai:laser_add(tag, [ribbon]): gives the laser targeter a laser on model tag `tag`, drawn as a ribbon (the
 * aicomponent_lasertargeter decl's laserPinpoint_ribbonDecl, or `ribbon`) from the tag to what it hits. The
 * game makes laser list entries only in two stock state classes, so other demons have none. It starts off;
 * answers true, or false and why. */
static int l_laser_add(lua_State *L)
{
    const char *tag = check_tag(L, 2, "laser_add", "a model tag");
    const char *ribbon = NULL;
    void *ai;
    int st;
    if (!lua_isnoneornil(L, 3)) ribbon = sh_script_check_name(L, 3, "laser_add", 1, NULL);
    NEED_OP(L, laser_add, "laser_add");
    ai = self_ai(L, "laser_add", NULL);
    st = ai ? g_engine->laser_add(ai, tag, ribbon) : -1;
    lua_pushboolean(L, st == 1);
    if (st == 1) return 1;
    lua_pushstring(L, st == 0 ? "the demon has no laser targeter (its entityDef names no aicomponent_lasertargeter decl)"
                     : st == -2 ? "no ribbon decl of that name is loaded"
                                : "the game's laser list could not be reached");
    return 2;
}

/* ai:laser_remove(tag): take the laser on `tag` away again. */
static int l_laser_remove(lua_State *L)
{
    const char *tag = check_tag(L, 2, "laser_remove", "a model tag");
    void *ai;
    NEED_OP(L, laser_remove, "laser_remove");
    ai = self_ai(L, "laser_remove", NULL);
    lua_pushboolean(L, ai && g_engine->laser_remove(ai, tag) == 1);
    return 1;
}

/* ai:rear_footsteps(front, rear): plays footstep table `rear` instead of `front` for ae_leftRearFoot and
 * ae_rightRearFoot (the game plays one table per gait for all four feet). Both are projectileImpactEffect
 * decls; call it once per gait table. Answers true, or false and why. */
static int l_rear_footsteps(lua_State *L)
{
    const char *front, *rear;
    char *keep;
    void *ai;
    int st;
    front = sh_script_check_name(L, 2, "rear_footsteps", 1, NULL);
    keep = _strdup(front);                 /* the next name may reuse the buffer */
    rear = sh_script_check_name(L, 3, "rear_footsteps", 1, NULL);
    if (g_engine && !g_engine->rear_footsteps) {
        free(keep);
        NEED_OP(L, rear_footsteps, "rear_footsteps");
    }
    ai = self_ai(L, "rear_footsteps", NULL);
    st = (ai && keep) ? g_engine->rear_footsteps(ai, keep, rear) : -1;
    free(keep);
    lua_pushboolean(L, st == 1);
    if (st == 1) return 1;
    lua_pushstring(L, st == -2 ? "one of the two footstep tables is not a loaded projectileImpactEffect decl"
                               : "the game's footstep table choice could not be reached");
    return 2;
}

/* ai:held([hand]) -> the decl of the item held in `hand` (the mod's own name, as equip takes it), or nil when
 * empty. It asks the engine because a clip's ae_equipInventoryItem can change the item. */
static int l_held(lua_State *L)
{
    char decl[512];
    void *ai;
    int hand = check_hand(L, 2, "held"), r;
    NEED_OP(L, held, "held");
    ai = self_ai(L, "held", NULL);
    if (!ai) { lua_pushnil(L); return 1; }
    if (!(hand = hand_of(ai, hand))) return refuse_no_hand(L, "held");
    decl[0] = 0;
    r = g_engine->held(ai, hand, decl, sizeof decl);
    if (r == 1 && decl[0]) lua_pushstring(L, own_name(L, decl));
    else lua_pushnil(L);
    return 1;
}

/* ai:posed_legs(): for a demon whose clips pose thigh, shin and foot themselves (as Eternal's do), takes the
 * leg rig's targets and poles every frame from the blended clips' legs before the game grounds them, so added
 * layers carry through and feet still follow slopes. Call once after spawn; answers true, or false and why. */
static int l_posed_legs(lua_State *L)
{
    void *ai;
    int st;
    NEED_OP(L, posed_legs, "posed_legs");
    ai = self_ai(L, "posed_legs", NULL);
    st = ai ? g_engine->posed_legs(ai) : -1;
    lua_pushboolean(L, st == 1);
    if (st == 1) return 1;
    lua_pushstring(L, st == 0 ? "the demon's model has no leg rig (its skeleton lacks the rig's joints)"
                              : "the game's leg rig could not be reached");
    return 2;
}

/* ai:fk_reference_pose(): the fk effectors take their reference pose from the poseReferenceAnim their fkGraph
 * names, as Eternal's do, instead of the web's current leaf (which makes head and cannon jump when a blend's
 * new clip turns heavier). Call once after spawn; answers true, or false and why. */
static int l_fk_reference_pose(lua_State *L)
{
    void *ai;
    int st;
    NEED_OP(L, fk_reference_pose, "fk_reference_pose");
    ai = self_ai(L, "fk_reference_pose", NULL);
    st = ai ? g_engine->fk_reference_pose(ai) : -1;
    lua_pushboolean(L, st == 1);
    if (st == 1) return 1;
    lua_pushstring(L, "the game's fk reference pose could not be reached");
    return 2;
}

/* ai:wound_damage_counts(true|false): with true, each gore wound opens on the damage that landed in its own
 * clipping spheres (a per-wound counter against its threshold), where the game counts the whole damage
 * group's lost health (script_api_ai.h, "Wound damage counts"). false keeps the game's rule and the counts. */
static int l_wound_damage_counts(lua_State *L)
{
    void *ai;
    int st;
    if (lua_type(L, 2) != LUA_TBOOLEAN)
        sh_script_refuse(L, "\"wound_damage_counts\" needs true or false, got %s", luaL_typename(L, 2));
    NEED_OP(L, wound_damage_counts, "wound_damage_counts");
    ai = self_ai(L, "wound_damage_counts", NULL);
    st = ai ? g_engine->wound_damage_counts(ai, lua_toboolean(L, 2)) : -1;
    lua_pushboolean(L, st == 1);
    if (st == 1) return 1;
    lua_pushstring(L, st == 0 ? "too many demons count their wounds' damage in this map"
                              : "the game's wound test could not be reached");
    return 2;
}

/* ai:eternal_interrupts(): the demon's animation orders carry Eternal's interrupt mode (sh_ai_order_interrupt),
 * so a change and a forced via nest over a running blend instead of waiting or jumping the pose. Nodes with
 * AW_CF_USE_MULTIPLE_INTERRUPT nest in either mode. Call once after spawn; answers true, or false and why. */
static int l_eternal_interrupts(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai;
    ai_rec *r;
    NEED_OP(L, interrupt_blend, "eternal_interrupts");
    ai = self_ai(L, "eternal_interrupts", &h);
    if (!ai || !(r = park(ai, h))) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "the demon could not be taken over");
        return 2;
    }
    r->eternal_interrupts = 1;
    lua_pushboolean(L, 1);
    return 1;
}

/* Whether a non-demon entity has a gore component wound_hides can serve (an idGoreEntity of a mod). Set by
 * script_api_anim_body.c; NULL keeps wound_hides to demons. */
static int (*g_gore_owner_test)(void *ent);
void sh_script_ai_set_gore_owner_test(int (*fn)(void *ent)) { g_gore_owner_test = fn; }

/* ai:wound_hides(wound, { mesh, ... }): hides the named meshes of the model, as a damage group's armour
 * hideMeshes does, when the game shows the gorewounds decl `wound` (which has no hide list of its own).
 * Call once per wound after spawn; answers true, or false and why. */
static int l_wound_hides(lua_State *L)
{
    sh_script_handle h = (sh_script_handle)sh_script_check_entity(L, 1, "wound_hides");
    const char *wound = sh_script_check_name(L, 2, "wound_hides", 1, NULL);
    const char **names;
    lua_Unsigned count;
    void *ai;
    int st, i;

    NEED_OP(L, wound_hides, "wound_hides");
    if (!g_engine)
        sh_script_refuse(L, "\"wound_hides\" is not available in this session (Snapmap+ could "
                            "not find the game's AI functions; see the backend log)");
    if (lua_type(L, 3) != LUA_TTABLE)
        return luaL_error(L, "\"wound_hides\" needs a list of mesh names here, got %s", luaL_typename(L, 3));
    wound = lua_pushstring(L, wound);
    count = lua_rawlen(L, 3);
    if (count > INT_MAX - 2 || count > SIZE_MAX / sizeof *names)
        return luaL_error(L, "\"wound_hides\" mesh list is too large");
    luaL_checkstack(L, (int)count + 2, "wound_hides mesh list");
    names = (const char **)lua_newuserdatauv(L, (size_t)count * sizeof *names, 0);
    for (i = 0; i < (int)count; i++) {
        lua_rawgeti(L, 3, i + 1);
        if (lua_type(L, -1) != LUA_TSTRING)
            return luaL_error(L, "\"wound_hides\" needs mesh names in its list, got %s at %d", luaL_typename(L, -1), i + 1);
        names[i] = lua_tostring(L, -1);
    }
    ai = h ? g_engine->entity(h) : NULL;
    if (ai && !g_engine->is_ai(ai) && !(g_gore_owner_test && g_gore_owner_test(ai))) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "this entity is neither a demon nor an entity with a gore component");
        return 2;
    }
    st = ai ? g_engine->wound_hides(ai, wound, names, (int)count) : -1;
    lua_pushboolean(L, st == 1);
    if (st == 1) return 1;
    lua_pushstring(L, st == -2 ? "the wound is not a loaded gorewounds decl"
                    : st == -3 ? "the demon's model has no mesh of one of these names"
                               : "the game's wound display could not be reached");
    return 2;
}

static int l_wound_effect(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "wound_effect", NULL);
    const char *condition = sh_script_api_check_text(L, 3, "wound_effect", "an effect condition", SH_SCRIPT_TEXT_ANY);
    const char *wound = sh_script_check_name(L, 2, "wound_effect", 1, NULL);
    int result;
    NEED_OP(L, wound_effect, "wound_effect");
    if (!g_engine) return sh_script_refuse(L, "\"wound_effect\" is unavailable in this session");
    if (ent && !g_engine->is_ai(ent) && !(g_gore_owner_test && g_gore_owner_test(ent))) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "this entity has no gore component");
        return 2;
    }
    result = ent ? g_engine->wound_effect(ent, wound, condition) : -1;
    lua_pushboolean(L, result == 1);
    if (result == 1) return 1;
    lua_pushstring(L, result == -2 ? "the wound is not a loaded gorewounds decl" :
                      result == -3 ? "the effect condition is unavailable" : "the game's wound display could not be reached");
    return 2;
}

static int l_wound_disables_hit_group(lua_State *L)
{
    const char *call = "wound_disables_hit_group";
    void *actor = sh_script_api_entity(L, 1, call, NULL);
    const char *group = sh_script_api_check_text(L, 3, call, "a hit group name", SH_SCRIPT_TEXT_ANY);
    const char *wound = sh_script_check_name(L, 2, call, 1, NULL);
    int result;
    NEED_OP(L, wound_disables_hit_group, "wound_disables_hit_group");
    if (!g_engine || !actor || !g_engine->is_ai(actor))
        return sh_script_refuse(L, "wound_disables_hit_group needs an owned demon");
    result = g_engine->wound_disables_hit_group(actor, wound, group);
    lua_pushboolean(L, result == 1);
    if (result == 1) return 1;
    lua_pushstring(L, result == -2 ? "the wound is not a loaded gorewounds declaration" :
                                    "the game's animated hit test could not be registered");
    return 2;
}

static const char *check_node(lua_State *L, int idx, const char *call, const char *what)
{
    size_t n = 0, i;
    const char *s = lua_type(L, idx) == LUA_TSTRING ? lua_tolstring(L, idx, &n) : NULL;
    if (!s || !n)
        sh_script_refuse(L, "\"%s\" needs %s as \"subweb/state\" text, got %s", call, what,
                         lua_isnoneornil(L, idx) ? "nothing" : luaL_typename(L, idx));
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') ||
              s[i] == '_' || s[i] == '/' || s[i] == '.'))
            sh_script_refuse(L, "\"%s\": \"%s\" is not an animWeb node name (letters, digits, _ / and . only)", call, s);
    return s;
}

/* ai:animation_fits(node, [opts]) -> true, index | false | nil, "searching". Tests the node's
 * animations' root motion, turned by the demon's facing, with the TF_* words of `tests` (see k_tests); `side`
 * picks one animation, else all are tried in order or shuffled by `seed` (above 0). */
static int l_anim_valid(lua_State *L)
{
    sh_script_handle h = 0;
    const char *node = check_node(L, 2, "animation_fits", "the animWeb node");
    const char *words;
    char bad[64];
    unsigned tests;
    int side = -1, st, index = -1;
    unsigned seed = 0;
    void *ai;
    ai_rec *r;
    if (lua_isnoneornil(L, 3)) { lua_settop(L, 2); lua_newtable(L); }
    luaL_checktype(L, 3, LUA_TTABLE);
    lua_settop(L, 3);
    lua_getfield(L, 3, "tests");
    lua_getfield(L, 3, "side");
    lua_getfield(L, 3, "seed");
    lua_remove(L, 3);
    words = lua_isnil(L, 3) ? "VALIDATE_ANIM_DELTA" : NULL;
    if (!words) {
        if (lua_type(L, 3) != LUA_TSTRING)
            sh_script_refuse(L, "\"animation_fits\" needs its tests as words, as \"TF_BOUNDS TF_NAV_ENDPOINT\", got %s",
                             luaL_typename(L, 3));
        words = lua_tostring(L, 3);
    }
    tests = sh_ai_tests_parse(words, bad, sizeof bad);
    if (!tests && bad[0])
        sh_script_refuse(L, "\"animation_fits\" does not know the test \"%s\"; use TF_NAV_DIRECT, TF_NAV_ENDPOINT, "
                         "TF_CLAMP_TO_GROUND, TF_BOUNDS, TF_EYE_VISIBILITY, TF_MUZZLE_VISIBILITY, "
                         "TF_TRANSLATION_TO_ENEMY_FORCE, TF_AVOID_ENEMY_FOV, TF_FLIGHT_LINE or VALIDATE_ANIM_DELTA", bad);
    if (!lua_isnoneornil(L, 4)) {
        if (!lua_isinteger(L, 4) || lua_tointeger(L, 4) < 0 || lua_tointeger(L, 4) > 63)
            sh_script_refuse(L, "\"animation_fits\" needs the animation to try as a whole number from 0 to 63");
        side = (int)lua_tointeger(L, 4);
    }
    if (!lua_isnoneornil(L, 5)) {
        if (!lua_isinteger(L, 5) || lua_tointeger(L, 5) < 1 || lua_tointeger(L, 5) > 0x7FFFFFFF)
            sh_script_refuse(L, "\"animation_fits\" needs its order seed as a whole number from 1 to 2147483647");
        seed = (unsigned)lua_tointeger(L, 5);
    }
    NEED_OP(L, anim_valid, "animation_fits");
    ai = self_ai(L, "animation_fits", &h);
    if (!ai || !(r = rec_of(h))) { lua_pushnil(L); return 1; }
    st = g_engine->anim_valid(ai, node, tests, side, seed, &index);
    if (st == 1) { lua_pushboolean(L, 1); lua_pushinteger(L, index); return 2; }
    if (st == 0) { lua_pushboolean(L, 0); return 1; }
    lua_pushnil(L);
    lua_pushstring(L, st == 2 ? "searching" : "no such node");
    return 2;
}

/* ------------------------------------------- forced animation through a via */

#define AI_FORCE_VIA_FRAMES 600   /* a via node not seen this many frames is given up */
typedef struct ai_force_via {
    sh_script_handle handle;
    char *dest;              /* malloc'd node names */
    char *via;
    uint32_t issued, timeout;
    int asked;               /* the destination was asked of the web */
} ai_force_via;
/* One per demon with a forced via standing; the list grows. Game thread. */
static ai_force_via *g_force_via;
static int g_nforce, g_cforce;

static void force_via_drop(int i)
{
    free(g_force_via[i].dest);
    free(g_force_via[i].via);
    g_force_via[i] = g_force_via[--g_nforce];
}

static void force_via_reset(void) { while (g_nforce) force_via_drop(g_nforce - 1); }

/* Every frame: once a forced via node plays, the web is asked for the destination (ssaction_ChangeAnimState)
 * and goes there when the clip ends (sh_ai_force_via_next). */
static uint32_t g_seen_frame;

static int animation_interrupted(void *ai)
{
#ifdef SH_DIAG
    if (ai == sh_diag_hold_entity) return 1;
#endif
    return g_engine->body_status && g_engine->body_status(ai, SH_AI_BODY_REACTING) != 0;
}

#ifdef SH_DIAG
/* A paused pose cannot finish a step. Cancel the active wait as well as the
 * destination. A native transition can start another step during the pin. */
static void prepare_inspector_hold(void)
{
    static sh_script_handle last;
    void *held = sh_diag_hold_entity;
    if (held) {
        for (int i = 0; i < g_nrecs; ++i) {
            ai_rec *r = g_recs[i];
            if (!r->handle || g_engine->entity(r->handle) != held) continue;
            sh_ai_step_state st;
            int in_flight = step_in_flight(held, &st);
            if (last == r->handle && !st.moving) return;
            last = r->handle;
            end_pursuit(held, r);
            if (g_engine->clear_move) g_engine->clear_move(held);
            if (in_flight && g_engine->step_interrupt) (void)g_engine->step_interrupt(held);
            if (g_engine->reset_motion_correction) g_engine->reset_motion_correction(held);
            r->has_dest = r->facing = 0;
            r->move.state = SH_AI_MOVE_NONE;
            return;
        }
    }
    last = 0;
}
#endif

static void force_via_step(void)
{
    int i;
    uint32_t frame;
    if (!g_engine || sh_script_realm() == SH_API_REALM_CLIENT) return;
    /* the frame count restarts with each map, which drops the per-demon records */
    frame = g_engine->frame();
    if (frame < g_seen_frame) {
        sh_ai_pain_records_reset();
        sh_wound_count_reset();
        force_via_reset();
    }
    g_seen_frame = frame;
#ifdef SH_DIAG
    prepare_inspector_hold();
#endif
    for (i = 0; i < g_nforce; i++) {
        ai_force_via *f = &g_force_via[i];
        void *ai;
        int requested = 0;
        unsigned flags;
        char *dest = sh_script_api_anim_dest_of(f->handle);
        ai = g_engine->entity(f->handle);
        if (!ai || !dest || _stricmp(dest, f->dest) || animation_interrupted(ai)) {
            force_via_drop(i--);                      /* gone, or another animation was asked for since */
            continue;
        }
        flags = sh_script_api_anim_flags(f->handle, ai, &requested);
        switch (sh_ai_force_via_next(flags, f->asked, g_engine->frame() - f->issued, f->timeout)) {
        case SH_AI_FORCE_VIA_DONE:
            force_via_drop(i--);
            break;
        case SH_AI_FORCE_VIA_ASK_DEST:
            /* the forced node plays: asking for the destination now lets the web leave it when the clip ends */
            f->asked = 1;
            (void)sh_script_ai_anim(ai, f->handle, f->dest, NULL, SH_AI_ORDER_VIA_DEST, 0);
            break;
        default:
            break;
        }
    }
}

/* ai:force_animation_via(dest, via, [blend]): plays `via` now whatever the web is doing (blending `blend`
 * seconds), then goes to `dest`; animation_event reports VIA_BLEND_IN_START, VIA_BLEND_OUT_START, DEST_REACHED. */
static int l_on_ground(lua_State *L)
{
    void *ai = self_ai(L, "on_ground", NULL);
    int value = ai && g_engine->on_ground ? g_engine->on_ground(ai) : -1;
    if (value < 0) lua_pushnil(L);
    else lua_pushboolean(L, value);
    return 1;
}

static int l_flight_enabled(lua_State *L)
{
    void *ai = self_ai(L, "flight_enabled", NULL);
    int set = -1, value;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TBOOLEAN);
        set = lua_toboolean(L, 2);
    }
    value = ai && g_engine->flight_enabled ? g_engine->flight_enabled(ai, set) : -1;
    if (value < 0) lua_pushnil(L);
    else lua_pushboolean(L, value);
    return 1;
}

static int l_flight_traversal(lua_State *L)
{
    void *ai = self_ai(L, "flight_traversal", NULL);
    int value = ai && g_engine->flight_traversal ? g_engine->flight_traversal(ai) : -1;
    if (value < 0) lua_pushnil(L);
    else lua_pushboolean(L, value);
    return 1;
}

static int l_flight_bank(lua_State *L)
{
    void *ai = self_ai(L, "flight_bank", NULL);
    float bank;
    if (ai && g_engine->flight_bank && g_engine->flight_bank(ai, &bank)) lua_pushnumber(L, bank);
    else lua_pushnil(L);
    return 1;
}

static int l_level_flight(lua_State *L)
{
    void *ai = self_ai(L, "level_flight", NULL);
    lua_pushboolean(L, ai && g_engine->level_flight && g_engine->level_flight(ai));
    return 1;
}

static int l_flight_traversals_ahead(lua_State *L)
{
    void *ai = self_ai(L, "flight_traversals_ahead", NULL);
    int value = ai && g_engine->flight_traversals_ahead ? g_engine->flight_traversals_ahead(ai) : -1;
    if (value < 0) lua_pushnil(L);
    else lua_pushboolean(L, value);
    return 1;
}

static int l_charge_destination(lua_State *L)
{
    void *ai = self_ai(L, "charge_destination", NULL);
    float pos[3];
    if (ai && g_engine->charge_destination && g_engine->charge_destination(ai, pos)) push_vec(L, pos);
    else lua_pushnil(L);
    return 1;
}

static int l_configure_charge(lua_State *L)
{
    float values[8];
    void *ai = self_ai(L, "configure_charge", NULL);
    if (!lua_istable(L, 2)) return sh_script_refuse(L, "configure_charge needs a settings table");
    for (int i = 0; i < 8; ++i) {
        values[i] = opt_num_field(L, 2, sh_ai_charge_fields[i], -1, "configure_charge", 0, i == 7 ? 180 : AI_ANY);
        if (values[i] < 0) return sh_script_refuse(L, "configure_charge needs %s", sh_ai_charge_fields[i]);
    }
    lua_pushboolean(L, ai && g_engine->configure_charge && g_engine->configure_charge(ai, values));
    return 1;
}

static int l_detonate(lua_State *L)
{
    void *ai = self_ai(L, "detonate", NULL);
    lua_pushboolean(L, ai && g_engine->detonate && g_engine->detonate(ai));
    return 1;
}

static int l_flight_area(lua_State *L)
{
    float pos[3], nearest[3], dx, dy, dz, limit, squared;
    double radius = 0;
    void *ai = self_ai(L, "flight_area", NULL);
    check_vec(L, 2, "flight_area", pos);
    if (sh_script_api_opt_number(L, 3, "flight_area", "the maximum distance", &radius) && radius < 0)
        return sh_script_refuse(L, "\"flight_area\" needs a maximum distance of zero or more");
    if (ai && g_engine->flight_area && g_engine->flight_area(ai, pos, nearest)) {
        dx = pos[0] - nearest[0];
        dy = pos[1] - nearest[1];
        dz = pos[2] - nearest[2];
        squared = dx*dx + dy*dy + dz*dz;
        limit = (float)radius;
        if (squared == 0 || squared < limit*limit) {
            push_vec(L, nearest);
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

static int l_reset_motion_correction(lua_State *L)
{
    void *ai = self_ai(L, "reset_motion_correction", NULL);
    if (!ai) { lua_pushboolean(L, 0); return 1; }
    if (!g_engine->reset_motion_correction)
        return sh_script_refuse(L, "The game's animation correction reset is unavailable in this session");
    lua_pushboolean(L, g_engine->reset_motion_correction(ai));
    return 1;
}

static int l_anim_force_via(lua_State *L)
{
    sh_script_handle h = 0;
    const char *dest = check_node(L, 2, "force_animation_via", "the node to end in");
    const char *via = check_node(L, 3, "force_animation_via", "the node to force first");
    double blend = 0;
    void *ai;
    int i, slot = -1;
    char *d, *v;
    if (sh_script_api_opt_number(L, 4, "force_animation_via", "the blend time in seconds", &blend) && !(blend >= 0))
        sh_script_refuse(L, "\"force_animation_via\" needs a blend time of 0 seconds or more, got %g", blend);
    uint32_t timeout = AI_FORCE_VIA_FRAMES;
    if (!lua_isnoneornil(L, 5)) {
        lua_Integer frames;
        luaL_checktype(L, 5, LUA_TTABLE);
        lua_getfield(L, 5, "timeout_frames");
        frames = luaL_optinteger(L, -1, timeout);
        if (frames < 1 || frames > UINT32_MAX) return sh_script_refuse(L, "force_animation_via needs a positive frame count");
        timeout = (uint32_t)frames;
        lua_pop(L, 1);
    }
    ai = self_ai(L, "force_animation_via", &h);
    if (!ai) return action(L, 0);
    for (i = 0; i < g_nforce; i++) if (g_force_via[i].handle == h) { slot = i; break; }
    sh_script_api_anim_request(h, dest, via);
    if (!sh_script_ai_anim(ai, h, via, NULL, SH_AI_ORDER_FORCE_VIA, (int)(blend * 1000.0 + 0.5))) return action(L, 0);
    d = _strdup(dest);
    v = _strdup(via);
    if (!d || !v) { free(d); free(v); return luaL_error(L, "not enough memory"); }
    if (slot < 0) {
        if (g_nforce == g_cforce) {
            int cap = g_cforce ? g_cforce * 2 : 16;
            ai_force_via *grown = (ai_force_via *)realloc(g_force_via, (size_t)cap * sizeof *grown);
            if (!grown) { free(d); free(v); return luaL_error(L, "not enough memory"); }
            g_force_via = grown;
            g_cforce = cap;
        }
        slot = g_nforce++;
    } else {
        free(g_force_via[slot].dest);
        free(g_force_via[slot].via);
    }
    memset(&g_force_via[slot], 0, sizeof g_force_via[slot]);
    g_force_via[slot].handle = h;
    g_force_via[slot].dest = d;
    g_force_via[slot].via = v;
    g_force_via[slot].issued = g_engine->frame();
    g_force_via[slot].timeout = timeout;
    return action(L, 1);
}

/* ----------------------------------------------------- places and routes */

static void push_points(lua_State *L, float (*p)[3], int n)
{
    int i;
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++) { push_vec(L, p[i]); lua_rawseti(L, -2, i + 1); }
}

/* ai:path_points(pos[, with_length]) -> the navigation path and optionally its measured length,
 * nil, "searching" while the engine finds it, nil, "no path" when there is none. */
static int l_path_points(lua_State *L)
{
    sh_script_handle h = 0;
    float goal[3];
    void *ai;
    ai_path_read *q;
    int st, with_length = lua_toboolean(L, 3);
    check_target(L, 2, "path_points");
    NEED_OP(L, path_points, "path_points");
    ai = self_ai(L, "path_points", &h);
    if (!ai) { lua_pushnil(L); return 1; }
    if (!target_point(L, 2, "path_points", goal, NULL)) { lua_pushnil(L); lua_pushstring(L, "no path"); return 2; }
    q = read_script_path(ai, h, path_target(L, "path_points"), goal, 1);
    st = q ? q->status : -1;
    if (st == 0) {
        float length = q->length;
        if (q->count > 0) push_points(L, q->points, q->count);
        else push_points(L, &goal, 1);   /* already there */
        if (with_length) { lua_pushnumber(L, length); return 2; }
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, st == 1 ? "searching" : st == 2 ? "no path" : "unavailable");
    return 2;
}

/* ai:firing_position(parms) -> pos | nil, "searching" | nil, "none". parms: target (default its enemy), kind
 * ("any", "new", "superior", "reposition"), min, max, ideal, visible (default true), count, path_weight and
 * parms (carried, not read). */
static int l_firing_position(lua_State *L)
{
    sh_script_handle h = 0;
    sh_ai_position_query q;
    float out[3];
    void *ai;
    ai_rec *r;
    int st, has_target;
    memset(&q, 0, sizeof q);
    if (lua_type(L, 2) != LUA_TTABLE)
        sh_script_refuse(L, "\"firing_position\" takes a table of settings, as { kind = \"new\", ideal = 600 }, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    lua_pushnil(L);
    while (lua_next(L, 2)) {
        const char *k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : NULL;
        static const char *const known[] = { "target", "kind", "min", "max", "ideal", "visible", "count",
                                             "path_weight", "parms", NULL };
        int j, ok = 0;
        for (j = 0; k && known[j]; j++) if (!strcmp(k, known[j])) ok = 1;
        if (!ok)
            sh_script_refuse(L, "\"firing_position\" knows target, kind, min, max, ideal, visible, count, path_weight "
                             "and parms, not \"%s\"", k ? k : "?");
        lua_pop(L, 1);
    }
    lua_getfield(L, 2, "kind");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING || (q.kind = sh_ai_position_kind(lua_tostring(L, -1))) < 0)
            sh_script_refuse(L, "\"firing_position\": kind is \"any\", \"new\", \"superior\" or \"reposition\"");
    }
    lua_pop(L, 1);
    q.min = opt_num_field(L, 2, "min", 0, "firing_position", 0, AI_ANY);
    q.max = opt_num_field(L, 2, "max", 2048, "firing_position", 0, AI_ANY);
    if (q.max < q.min) sh_script_refuse(L, "\"firing_position\": max must not be less than min");
    q.ideal = opt_num_field(L, 2, "ideal", (q.min + q.max) / 2, "firing_position", q.min, q.max);
    q.count = (int)opt_num_field(L, 2, "count", 8, "firing_position", 2, 2147483520.0f);
    q.path_weight = opt_num_field(L, 2, "path_weight", 0.5f, "firing_position", 0, AI_ANY);
    lua_getfield(L, 2, "visible");
    q.visible = lua_isnil(L, -1) ? 1 : lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 2, "target");
    has_target = !lua_isnil(L, -1);
    if (has_target && !is_entity(L, -1) && lua_type(L, -1) != LUA_TTABLE)
        sh_script_refuse(L, "\"firing_position\": target must be an entity or a position");
    if (has_target && lua_type(L, -1) == LUA_TTABLE) check_vec(L, lua_gettop(L), "firing_position", q.at);
    NEED_OP(L, firing_position, "firing_position");
    ai = self_ai(L, "firing_position", &h);
    if (!ai || !(r = rec_of(h))) { lua_pushnil(L); return 1; }
    if (has_target && is_entity(L, -1)) {
        if (!target_point(L, lua_gettop(L), "firing_position", q.at, &q.target)) {
            lua_pushnil(L); lua_pushstring(L, "none"); return 2;
        }
    } else if (!has_target) {
        q.target = g_engine->enemy(ai);
        if (!q.target || !g_engine->origin(q.target, q.at)) { lua_pushnil(L); lua_pushstring(L, "none"); return 2; }
    }
    st = g_engine->firing_position(ai, &q, out);
    if (st == 0) { push_vec(L, out); return 1; }
    lua_pushnil(L);
    lua_pushstring(L, st == 1 ? "searching" : st == 2 ? "none" : "unavailable");
    return 2;
}

/* The length of the array a Lua list field holds (its [1], [2], ... or "times[1]" keys), -1 when not a table. */
static int list_len(lua_State *L, int idx, const char *field, const char *prefix)
{
    int n = 0;
    lua_getfield(L, idx, field);
    if (lua_type(L, -1) != LUA_TTABLE) { lua_pop(L, 1); return -1; }
    for (;;) {
        char key[48];
        int none;
        lua_rawgeti(L, -1, n + 1);
        none = lua_isnil(L, -1);
        lua_pop(L, 1);
        if (none) {
            _snprintf_s(key, sizeof key, _TRUNCATE, "%s[%d]", prefix, n + 1);
            lua_getfield(L, -1, key);
            none = lua_isnil(L, -1);
            lua_pop(L, 1);
        }
        if (none) break;
        n++;
    }
    lua_pop(L, 1);
    return n;
}

/* A control table's knots from { times = {...}, values = {...} } (arrays, or "times[1]" keys). A value missing
 * for the last time is 0. Reads `cap` at most. */
static int read_list(lua_State *L, int idx, const char *field, const char *prefix, float *out, int cap)
{
    int n = 0, i;
    lua_getfield(L, idx, field);
    if (lua_type(L, -1) != LUA_TTABLE) { lua_pop(L, 1); return -1; }
    for (i = 1; i <= cap; i++) {
        char key[48];
        int isnum = 0;
        lua_Number v;
        lua_rawgeti(L, -1, i);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            _snprintf_s(key, sizeof key, _TRUNCATE, "%s[%d]", prefix, i);
            lua_getfield(L, -1, key);
        }
        if (lua_isnil(L, -1)) { lua_pop(L, 1); break; }
        v = lua_tonumberx(L, -1, &isnum);
        lua_pop(L, 1);
        if (!isnum || v != v) { lua_pop(L, 1); return -2; }
        out[n++] = (float)v;
    }
    lua_pop(L, 1);
    return n;
}

/* Knots as a list { {t = 0.2, v = 0.1}, ... } (as a brain keeps its control
 * tables) into the table (room for every one); the count, or -1 when the
 * list is not knots. */
static int read_knots(lua_State *L, int idx, sh_ai_table *tb)
{
    int n = 0, i, cap = (int)lua_rawlen(L, idx);
    for (i = 1; i <= cap; i++) {
        int t_ok = 0, v_ok = 0;
        lua_Number t, v;
        if (lua_rawgeti(L, idx, i) == LUA_TNIL) { lua_pop(L, 1); break; }
        if (lua_type(L, -1) != LUA_TTABLE) { lua_pop(L, 1); return -1; }
        lua_getfield(L, -1, "t"); t = lua_tonumberx(L, -1, &t_ok); lua_pop(L, 1);
        lua_getfield(L, -1, "v"); v = lua_tonumberx(L, -1, &v_ok); lua_pop(L, 1);
        lua_pop(L, 1);
        if (!t_ok || t != t) return -1;
        tb->t[n] = (float)t;
        tb->v[n] = v_ok && v == v ? (float)v : 0.0f;
        n++;
    }
    return n;
}

/* The spline at idx into q; its knot arrays are a userdata left on the
 * stack (the collector frees them after the call). */
static void check_spline(lua_State *L, int idx, sh_ai_spline_query *q)
{
    int tbl, field, nt, nv, i, room;
    float *v, *mem;
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"spline_clear\" needs the spline as a table { times = {...}, values = {...}, roll = 90 }, "
                         "got %s", lua_isnoneornil(L, idx) ? "nothing" : luaL_typename(L, idx));
    lua_getfield(L, idx, "table");
    field = lua_gettop(L);
    tbl = lua_type(L, -1) == LUA_TTABLE ? field : idx;
    if (lua_rawgeti(L, tbl, 1) == LUA_TTABLE) {
        lua_pop(L, 1);
        room = (int)lua_rawlen(L, tbl);
        mem = (float *)lua_newuserdatauv(L, (size_t)(room > 0 ? room : 1) * 2 * sizeof(float), 0);
        lua_insert(L, field);                 /* below the table field: kept to the end of the call */
        if (tbl == field) tbl++;
        field++;
        q->table.t = mem;
        q->table.v = mem + (room > 0 ? room : 1);
        nt = read_knots(L, tbl, &q->table);
        if (nt < 1)
            sh_script_refuse(L, "\"spline_clear\" needs the spline's knots as { {t = 0.5, v = 0.2}, ... } (t a number)");
    } else {
        int lt, lv;
        lua_pop(L, 1);
        lt = list_len(L, tbl, "times", "times");
        lv = list_len(L, tbl, "values", "values");
        room = (lt > 0 ? lt : 1) + (lv > 0 ? lv : 1);
        mem = (float *)lua_newuserdatauv(L, (size_t)(room + (lt > 0 ? lt : 1)) * sizeof(float), 0);
        lua_insert(L, field);                 /* below the table field: kept to the end of the call */
        if (tbl == field) tbl++;
        field++;
        q->table.t = mem;
        q->table.v = mem + (lt > 0 ? lt : 1);
        v = q->table.v + (lt > 0 ? lt : 1);
        nt = read_list(L, tbl, "times", "times", q->table.t, lt > 0 ? lt : 0);
        nv = read_list(L, tbl, "values", "values", v, lv > 0 ? lv : 0);
        if (nt < 1 || nv < 1 || nv > nt)
            sh_script_refuse(L, "\"spline_clear\" needs the spline's times and values (numbers, one value for each "
                             "time but the last)");
        for (i = 0; i < nt; i++) q->table.v[i] = i < nv ? v[i] : 0.0f;
    }
    for (i = 0; i < nt; i++)
        if (q->table.t[i] < 0 || q->table.t[i] > 1 || (i && q->table.t[i] < q->table.t[i - 1]))
            sh_script_refuse(L, "\"spline_clear\" needs the spline's times rising from 0 to 1");
    q->table.n = nt;
    lua_pop(L, 1);
    lua_getfield(L, idx, "roll");
    if (lua_type(L, -1) == LUA_TTABLE) { lua_getfield(L, -1, "value"); lua_remove(L, -2); }
    if (!lua_isnil(L, -1)) {
        int isnum = 0;
        lua_Number r = lua_tonumberx(L, -1, &isnum);
        if (!isnum || r != r || r < -360 || r > 360)
            sh_script_refuse(L, "\"spline_clear\": the spline's roll is degrees from -360 to 360");
        q->roll = (float)r;
    } else {
        q->roll = 90.0f;
    }
    lua_pop(L, 1);
}

/* ai:spline_clear(target, spline, seconds, [flags]) -> true, points | false. Tests the curve from the demon to
 * where the target will be `seconds` ahead, bent by the spline's table (roll 90 left, -90 right): clear when no
 * world geometry blocks it and, with "TF_NAV_GROUND", every point stands on the ground. */
static int l_spline_clear(lua_State *L)
{
    sh_script_handle h = 0;
    sh_ai_spline_query q;
    float (*pts)[3];
    double secs;
    void *ai, *t;
    int st, n = 0;
    memset(&q, 0, sizeof q);
    lua_settop(L, 5);   /* the arguments keep their places; the knot arrays go above them */
    sh_script_check_entity(L, 2, "spline_clear");
    check_spline(L, 3, &q);
    secs = sh_script_api_check_number(L, 4, "spline_clear", "the seconds ahead to predict the target");
    if (!(secs >= 0)) sh_script_refuse(L, "\"spline_clear\" needs the seconds ahead, 0 or more, got %g", secs);
    if (!lua_isnoneornil(L, 5)) {
        const char *f = lua_type(L, 5) == LUA_TSTRING ? lua_tostring(L, 5) : NULL;
        char bad[64];
        unsigned bits = f ? sh_ai_tests_parse(f, bad, sizeof bad) : 0;
        if (!f || (!bits && bad[0]) || (bits & ~SH_AI_TF_NAV_ENDPOINT))
            sh_script_refuse(L, "\"spline_clear\" knows the flag \"TF_NAV_GROUND\" only");
        q.nav_ground = bits != 0;
    }
    NEED_OP(L, spline_clear, "spline_clear");
    ai = self_ai(L, "spline_clear", &h);
    if (!ai) { lua_pushnil(L); return 1; }
    t = other_entity(L, 2, "spline_clear");
    if (!t || !g_engine->origin(t, q.to)) { lua_pushboolean(L, 0); return 1; }
    q.target = t;
    if (secs > 0) {
        sh_script_earg v;
        if (sh_script_api_event(t, "getLinearVelocity", NULL, 0, &v) && v.type == 'v') {
            q.to[0] += (float)(v.v[0] * secs);
            q.to[1] += (float)(v.v[1] * secs);
            q.to[2] += (float)(v.v[2] * secs);
        }
    }
    /* every knot's point and the two ends: the curve is never cut */
    pts = (float (*)[3])lua_newuserdatauv(L, (size_t)(q.table.n + 2) * sizeof *pts, 0);
    st = g_engine->spline_clear(ai, &q, pts, q.table.n + 2, &n);
    if (st == 1) { lua_pushboolean(L, 1); push_points(L, pts, n); return 2; }
    if (st == 0) { lua_pushboolean(L, 0); return 1; }
    lua_pushnil(L);
    return 1;
}

/* ------------------------------------------------------- what it is, pain */

/* e:monster_type() -> the engine's monster type of a demon ("AI_MONSTER_BARON"),
 * nil for an entity that is not a demon */
static int l_monster_type(lua_State *L)
{
    uint64_t h = sh_script_check_entity(L, 1, "monster_type");
    void *e;
    double v = 0;
    const char *name;
    if (!g_engine)
        sh_script_refuse(L, "\"monster_type\" is not available in this session (Snapmap+ could not find the game's AI "
                         "functions; see the backend log)");
    if (!h || !(e = g_engine->entity((sh_script_handle)h)) || !g_engine->is_ai(e)) { lua_pushnil(L); return 1; }
    if (!run(e, SH_AI_EV_GET_MONSTER_TYPE, NULL, 0, &v) || !(name = sh_ai_monster_name((uint32_t)v))) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, name);
    return 1;
}

/* ai:pain_string(text): the demon's pain clips are picked among those whose
 * pain graph string is `text` (as an attack sets it); ai:pain_string(nil)
 * gives the choice back to the engine's own string. */
static int l_pain_string(lua_State *L)
{
    const char *text = NULL;
    void *ai;
    if (!lua_isnoneornil(L, 2)) {
        size_t n = 0, i;
        if (lua_type(L, 2) != LUA_TSTRING) sh_script_refuse(L, "\"pain_string\" needs text or nil, got %s", luaL_typename(L, 2));
        text = lua_tolstring(L, 2, &n);
        for (i = 0; i < n; i++)
            if (!((text[i] >= 'a' && text[i] <= 'z') || (text[i] >= 'A' && text[i] <= 'Z') ||
                  (text[i] >= '0' && text[i] <= '9') || text[i] == '_' || text[i] == '.'))
                sh_script_refuse(L, "\"pain_string\": \"%s\" is not a usable string (letters, digits, _ and . only)", text);
        if (!n) text = NULL;
    }
    NEED_OP(L, pain_string, "pain_string");
    ai = self_ai(L, "pain_string", NULL);
    return action(L, ai && g_engine->pain_string(ai, text));
}

/* ai:block_pain(reaction, seconds): the engine's damage table may not choose
 * `reaction` ("PAIN_FALTER", ...) for the demon for that long. */
static int l_block_pain(lua_State *L)
{
    const char *name;
    double secs;
    int reaction = -1, i;
    void *ai;
    if (lua_type(L, 2) != LUA_TSTRING)
        sh_script_refuse(L, "\"block_pain\" needs a pain reaction name, as \"PAIN_FALTER\", got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    name = lua_tostring(L, 2);
    for (i = 1; i < SH_AI_PAIN_REACTIONS; i++) {
        const char *n = sh_script_combat_pain_name(i);
        if (n && (!_stricmp(name, n) || !_stricmp(name, n + 5))) reaction = i;
    }
    if (reaction < 0) sh_script_refuse(L, "\"block_pain\" does not know the pain reaction \"%s\"", name);
    secs = sh_script_api_check_number(L, 3, "block_pain", "the seconds to block it");
    if (secs < 0 || secs > 600) sh_script_refuse(L, "\"block_pain\" needs seconds from 0 to 600, got %g", secs);
    NEED_OP(L, block_pain, "block_pain");
    ai = self_ai(L, "block_pain", NULL);
    return action(L, ai && g_engine->block_pain(ai, reaction, (int)(secs * 1000.0 + 0.5)));
}

/* ai:request_pain(reaction [, damage]): asks the engine for a pain reaction as its own pain start does for a hit
 * (the pain graph picks the clip, `damage` sets the intensity). Refused while a pain at least as strong plays or
 * the reaction is blocked (block_pain). true when the alert cycle took it; false and why. */
static int l_request_pain(lua_State *L)
{
    const char *name;
    char why[96] = "";
    double damage = 0.0;
    int reaction = -1, i, r, joint = -1;
    void *ai;
    if (lua_type(L, 2) != LUA_TSTRING)
        sh_script_refuse(L, "\"request_pain\" needs a pain reaction name, as \"PAIN_FALTER\", got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    name = lua_tostring(L, 2);
    for (i = 1; i < SH_AI_PAIN_REACTIONS; i++) {
        const char *n = sh_script_combat_pain_name(i);
        if (n && (!_stricmp(name, n) || !_stricmp(name, n + 5))) reaction = i;
    }
    if (reaction < 0) sh_script_refuse(L, "\"request_pain\" does not know the pain reaction \"%s\"", name);
    if (!lua_isnoneornil(L, 3)) {
        damage = sh_script_api_check_number(L, 3, "request_pain", "the damage the pain answers");
        if (!(damage >= 0.0 && damage <= 1e9)) sh_script_refuse(L, "\"request_pain\" needs a damage from 0 to 1e9, got %g", damage);
    }
    if (!lua_isnoneornil(L, 4)) {
        lua_Integer id = luaL_checkinteger(L, 4);
        if (id < 0 || id > 255) sh_script_refuse(L, "\"request_pain\" needs a joint index from joints()");
        joint = (int)id;
    }
    NEED_OP(L, request_pain, "request_pain");
    ai = self_ai(L, "request_pain", NULL);
    if (!ai) { lua_pushboolean(L, 0); lua_pushstring(L, "the demon is gone"); return 2; }
    r = g_engine->request_pain(ai, reaction, (float)damage, joint, why, sizeof why);
    if (r > 0) { lua_pushboolean(L, 1); return 1; }
    lua_pushboolean(L, 0);
    lua_pushstring(L, r < 0 ? "the game's pain start is unavailable in this session" : why);
    return 2;
}

int sh_script_ai_park(void *ai, sh_script_handle h)
{
    return g_engine && ai && park(ai, h) != NULL;
}

/* The order as the engine's event; a demon with eternal_interrupts then gets the web's interrupt blend mode
 * Eternal's command would carry (sh_ai_order_interrupt). */
static int anim_send(void *ai, ai_rec *r, const char *dest, const char *via, int kind, int blend_ms)
{
    sh_ai_arg a[4];
    int ok, mode;
    a[0] = arg_i(SH_AI_ANIMWEB_BODY);
    a[1] = arg_s('1', dest);
    if (kind == SH_AI_ORDER_FORCE || kind == SH_AI_ORDER_FORCE_VIA) {
        a[2] = arg_i(blend_ms);
        a[3] = arg_i(SH_AI_ANIMWAIT_DONT_WAIT);
        ok = run(ai, SH_AI_EV_FORCE_ANIM_STATE, a, 4, NULL);
    } else if (via) {
        a[2] = arg_s('1', via);
        a[3] = arg_i(SH_AI_ANIMWAIT_DONT_WAIT);
        ok = run(ai, SH_AI_EV_CHANGE_ANIM_STATE_VIA, a, 4, NULL);
    } else {
        a[2] = arg_i(SH_AI_ANIMWAIT_DONT_WAIT);
        ok = run(ai, SH_AI_EV_CHANGE_ANIM_STATE, a, 3, NULL);
    }
    mode = sh_ai_order_interrupt(kind);
    if (ok && r) end_pursuit(ai, r);
    if (ok && r && r->eternal_interrupts && mode >= 0 && g_engine->interrupt_blend)
        (void)g_engine->interrupt_blend(ai, mode);
    return ok;
}

/* An order that is not forced. An idle order that stands ends with it, and a turn in place asked for under it
 * and not begun is ended first so no step begins behind the order. */
static int anim_give(void *ai, ai_rec *r, const char *dest, const char *via, int kind)
{
    sh_ai_step_state st;
    memset(&st, 0, sizeof st);
    st.idle_turn = -1;
    if (g_engine->step_state && g_engine->step_state(ai, &st) == 1 && st.moving && st.idle_turn >= 0 &&
        g_engine->clear_move)
        g_engine->clear_move(ai);
    return anim_send(ai, r, dest, via, kind, 0);
}

/* A step stage of the engine's animFSM ends when its animWeb command ends, but a script order sends the web
 * away so the command never ends and the FSM stalls for a second. So an order is held back while a step is in
 * flight and given when it ends; a forced order is given at once and the step's command is ended. */
int sh_script_ai_anim(void *ai, sh_script_handle h, const char *dest, const char *via, int force, int blend_ms)
{
    ai_rec *r;
    sh_ai_step_state st;
    if (!g_engine || !ai || !dest || !(r = park(ai, h))) return 0;
    if (force == SH_AI_ORDER_FORCE || force == SH_AI_ORDER_FORCE_VIA) {
        int in_flight = step_in_flight(ai, &st);
        anim_wait_drop(r);
        if (!anim_send(ai, r, dest, NULL, force, blend_ms)) return 0;
        if (in_flight && g_engine->step_interrupt) (void)g_engine->step_interrupt(ai);
        return 1;
    }
    if (step_in_flight(ai, &st)) {
        char *d = _strdup(dest), *v = via ? _strdup(via) : NULL;
        if (!d || (via && !v)) { free(d); free(v); return 0; }
        anim_wait_drop(r);
        r->wait_dest = d;
        r->wait_via = v;
        r->wait_kind = force;
        return 1;
    }
    anim_wait_drop(r);
    return anim_give(ai, r, dest, via, force);
}

/* A turn to the actor's own origin can fail to select a step. Likewise
 * returning from a via can leave an entity goal with no locomotion. Both
 * stay in MOVE on an unblended idle, with no travel or step to complete.
 * Allow the normal transition (about 0.23 s), then cancel the unstarted
 * move. A standing focus can choose a new step. The script sees a failed
 * travel order and can replan. Do not take over native orders or steps. */
static void finish_stalled_move(void *ai, ai_rec *r)
{
    sh_ai_step_state s = { 0 };
    int held;
    if (!ai || r->native_path || !g_engine->step_state || !g_engine->clear_move || !g_engine->body_status ||
        g_engine->step_state(ai, &s) != 1 || !s.moving || s.stage != SH_AI_STAGE_MOVE ||
        !(s.idle_seconds >= 0.45f)) return;
    held = s.idle_turn >= 0 && r->held_turn == s.idle_turn + 1;
    /* The SDK also hands a lost target to the scripted search branch.
     * It can start a search goal while the web stays in combat idle.
     * Cancel only that stalled goal. Leave search in charge of the body. */
    if (!held && !r->scripted_search && (s.idle_turn >= 0 || r->move.state != SH_AI_MOVE_RUNNING)) return;
    if (animation_interrupted(ai) || g_engine->body_status(ai, SH_AI_BODY_BUSY) != 0 ||
        g_engine->clear_move(ai) != 1) return;
    if (!held && !r->scripted_search) {
        end_pursuit(ai, r);
        r->has_dest = r->facing = 0;
        r->move.state = SH_AI_MOVE_FAILED;
    }
}

/* Every frame: an order held back is given once its step has ended. */
static void anim_wait_step(void)
{
    int i;
    if (!g_engine || sh_script_realm() == SH_API_REALM_CLIENT) return;
    for (i = 0; i < g_nrecs; i++) {
        ai_rec *r = g_recs[i];
        sh_ai_step_state st;
        void *ai;
        if (!r->wait_dest && !r->held_turn && !r->scripted_search && r->move.state != SH_AI_MOVE_RUNNING) continue;
        ai = r->handle ? g_engine->entity(r->handle) : NULL;
        if (!r->wait_dest) {
            finish_stalled_move(ai, r);
            continue;
        }
        if (!ai || animation_interrupted(ai) || !park(ai, r->handle)) { anim_wait_drop(r); continue; }
        if (step_in_flight(ai, &st)) continue;
        (void)anim_give(ai, r, r->wait_dest, r->wait_via, r->wait_kind);
        anim_wait_drop(r);
    }
}

static float dd_field(lua_State *L, int idx, const char *key, float lo, float hi)
{
    return opt_num_field(L, idx, key, 0.0f, "destructible", lo, hi);
}

/* Register the per-piece impulses to apply when this entity breaks. */
static int l_destructible(lua_State *L)
{
    const char *def;
    sh_ai_destruct_spec s;
    int i, n;
    if (sh_script_realm() == SH_API_REALM_CLIENT) {
        lua_pushboolean(L, 1);
        return 1;
    }
    def = sh_script_check_name(L, 1, "destructible", 0, NULL);
    memset(&s, 0, sizeof s);
    if (lua_type(L, 2) != LUA_TTABLE)
        sh_script_refuse(L, "\"destructible\" needs a table describing the destructible, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    s.ignore_external = opt_bool_field(L, 2, "ignore_external");
    s.max_speed = dd_field(L, 2, "max_speed", 0.0f, 1e6f);
    s.max_spin = dd_field(L, 2, "max_spin", 0.0f, 1e4f);
    lua_getfield(L, 2, "pieces");
    if (lua_type(L, -1) != LUA_TTABLE)
        sh_script_refuse(L, "\"destructible\" needs pieces, a list of the pieces' motions");
    n = (int)lua_rawlen(L, -1);
    if (n < 1) sh_script_refuse(L, "\"destructible\" needs at least one piece in pieces");
    /* the pieces live in a userdata under the list while they are read (a refusal frees them with it); the registry
     * keeps its own copy */
    s.piece = (sh_ai_destruct_piece *)lua_newuserdatauv(L, sizeof *s.piece * (size_t)n, 0);
    memset(s.piece, 0, sizeof *s.piece * (size_t)n);
    lua_insert(L, -2);
    for (i = 0; i < n; i++) {
        sh_ai_destruct_piece *p = &s.piece[i];
        int top = lua_gettop(L);
        lua_rawgeti(L, -1, i + 1);
        if (lua_type(L, -1) != LUA_TTABLE)
            sh_script_refuse(L, "\"destructible\" needs a table for piece %d, got %s", i + 1, luaL_typename(L, -1));
        p->preset = (int)dd_field(L, top + 1, "preset", 0.0f, 5.0f);
        p->lin_min = dd_field(L, top + 1, "min", 0.0f, 1e6f);
        p->lin_max = dd_field(L, top + 1, "max", 0.0f, 1e6f);
        p->spin_min = dd_field(L, top + 1, "spin_min", 0.0f, 1e4f);
        p->spin_max = dd_field(L, top + 1, "spin_max", 0.0f, 1e4f);
        p->pitch = dd_field(L, top + 1, "pitch", 0.0f, 360.0f);
        p->yaw = dd_field(L, top + 1, "yaw", 0.0f, 360.0f);
        p->bottom = dd_field(L, top + 1, "bottom", 0.0f, 180.0f);
        p->random_dir = opt_bool_field(L, top + 1, "random");
        lua_getfield(L, top + 1, "owner");
        p->owner_frame = lua_isnil(L, -1) ? 1 : lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, top + 1, "dir");
        if (!lua_isnil(L, -1)) check_vec(L, lua_gettop(L), "destructible", p->dir);
        lua_pop(L, 1);
        p->speed = dd_field(L, top + 1, "speed", -1e6f, 1e6f);
        p->spin = dd_field(L, top + 1, "spin", -1e4f, 1e4f);
        lua_settop(L, top);
        if (p->preset == SH_AI_PRESET_THRU_SQUARE) {
            lua_pushboolean(L, 0);
            lua_pushfstring(L, "piece %d uses DOOM Eternal's thru-square preset, which Snapmap+ does not carry", i + 1);
            return 2;
        }
    }
    s.n = n;
    lua_pop(L, 1);   /* the list; the pieces' userdata stays on the stack until the call returns */
    NEED_OP(L, destructible, "destructible");
    if (!g_engine || g_engine->destructible() != 1) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "the game's gore breakable spawn could not be reached");
        return 2;
    }
    if (!sh_ai_destructible_add(def, &s)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "there was not enough memory to keep the destructible");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

/* ai:snapmap_order(): takes the order SnapMap's Follow action gave the demon out of its temp memory: nil when
 * none waits, else { kind = "path" (target: first node), "entity" (target) or "position" (pos) }. The stock
 * FSM never sees the entry. */
static int l_snapmap_order(lua_State *L)
{
    static const char *const kinds[4] = { NULL, "path", "entity", "position" };
    sh_ai_order o;
    sh_ai_arg a;
    void *ai;
    sh_script_handle h;
    ai_rec *r;
    NEED_OP(L, snapmap_order, "snapmap_order");
    ai = self_ai(L, "snapmap_order", &h);
    r = ai ? rec_of(h) : NULL;
    if (r && (r->native_path || (r->empty_order && g_engine->frame && r->order_frame == g_engine->frame()))) {
        r->empty_order = 0;
        return action(L, 0);
    }
    if (!ai || g_engine->snapmap_order(ai, &o) != 1) return action(L, 0);
    memset(&a, 0, sizeof a);
    a.type = 's';
    a.s = SH_AI_ORDER_KEYS[o.kind];
    if (!run(ai, SH_AI_EV_TEMP_MEMORY_REMOVE, &a, 1, NULL)) return action(L, 0);
    lua_pushboolean(L, 1);
    lua_createtable(L, 0, 3);
    lua_pushstring(L, kinds[o.kind]);
    lua_setfield(L, -2, "kind");
    if (o.kind == SH_AI_ORDER_POSITION) {
        push_vec(L, o.pos);
        lua_setfield(L, -2, "pos");
    } else {
        sh_script_handle h = sh_script_handles_find(o.spawn_id, NULL);
        if (!h) h = sh_script_handles_ref(o.spawn_id);
        if (h) { sh_script_push_entity(L, h); lua_setfield(L, -2, "target"); }
    }
    return 2;
}

/* ai:release(): hands the demon back to its own behaviour (the park, above) until the script's next command,
 * dropping any held order, forced via, facing or move. */
static int release_body(void *ai, sh_script_handle h, int scripted_combat)
{
    int i;
    if (g_engine->release(ai, scripted_combat) != 1) return 0;
    for (i = 0; i < g_nrecs; i++) {
        ai_rec *r = g_recs[i];
        if (r->handle != h) continue;
        end_pursuit(ai, r);
        anim_wait_drop(r);
        r->walk = 0;
        r->scripted_search = scripted_combat;
        r->held_turn = 0;
        r->facing = 0;
        r->has_dest = 0;
        r->move.state = SH_AI_MOVE_ARRIVED;
    }
    for (i = 0; i < g_nforce; i++)
        if (g_force_via[i].handle == h) force_via_drop(i--);
    return 1;
}

static int l_release(lua_State *L)
{
    sh_script_handle h;
    void *ai;
    NEED_OP(L, release, "release");
    ai = self_ai(L, "release", &h);
    lua_pushboolean(L, ai && release_body(ai, h, lua_isboolean(L, 2) && lua_toboolean(L, 2)));
    return 1;
}

/* Request script ownership. Initial body commands can be overwritten while native idle is still leaving. */
static int l_reclaim(lua_State *L)
{
    sh_script_handle h = 0;
    void *ai = self_ai(L, "reclaim", &h);
    int scripted_combat = lua_isboolean(L, 2) && lua_toboolean(L, 2);
    lua_pushboolean(L, ai && g_engine && g_engine->body_status && park_body(ai, h, scripted_combat) &&
                       g_engine->body_status(ai, SH_AI_BODY_SCRIPT_READY) == 1);
    return 1;
}

/* Leave a Follow Path entry for the stock FSM to take. The Enemy SDK yields until that FSM returns the body. */
static int l_native_follow_path(lua_State *L)
{
    sh_script_handle h;
    sh_ai_order o;
    ai_rec *r;
    void *ai;
    int pending;
    if (!g_engine || !g_engine->snapmap_order || !g_engine->body_status || !g_engine->release) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ai = self_ai(L, "native_follow_path", &h);
    if (!ai || !(r = rec_of(h))) { lua_pushboolean(L, 0); return 1; }
    pending = g_engine->snapmap_order(ai, &o);
    r->empty_order = pending == 0 && g_engine->frame != NULL;
    if (r->empty_order) r->order_frame = g_engine->frame();
    if (pending == 1 && o.kind == SH_AI_ORDER_PATH) {
        if (!r->native_path && g_engine->body_status(ai, SH_AI_BODY_PATH) >= 0)
            r->native_path = release_body(ai, h, 0);
    } else if (r->native_path && pending >= 0 && g_engine->body_status(ai, SH_AI_BODY_BUSY) == 0) {
        r->native_path = 0;
    }
    lua_pushboolean(L, r->native_path);
    return 1;
}

/* ai:anim_variable(name, value): sets the anim web variable `name` (as "hangoutIndex" in anim[hangoutIndex])
 * by the engine's set-by-name; true when set, false when the web has no such variable. */
static int l_anim_variable(lua_State *L)
{
    const char *name;
    size_t n = 0, i;
    double v;
    void *ai;
    int st;
    if (lua_type(L, 2) != LUA_TSTRING)
        sh_script_refuse(L, "\"anim_variable\" needs the variable's name (a string), got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    name = lua_tolstring(L, 2, &n);
    if (!n) sh_script_refuse(L, "\"anim_variable\" needs the variable's name, got an empty string");
    for (i = 0; i < n; i++)
        if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= '0' && name[i] <= '9') || name[i] == '_'))
            sh_script_refuse(L, "\"anim_variable\": \"%s\" is not a variable name (letters, digits and _ only)", name);
    v = sh_script_api_check_number(L, 3, "anim_variable", "the value");
    if (v != v || v > 1e9 || v < -1e9) sh_script_refuse(L, "\"anim_variable\" needs a value from -1e9 to 1e9, got %g", v);
    NEED_OP(L, anim_variable, "anim_variable");
    ai = self_ai(L, "anim_variable", NULL);
    st = ai ? g_engine->anim_variable(ai, name, (float)v) : 0;
    if (st < 0) sh_script_refuse(L, "\"anim_variable\" could not reach this demon's anim web");
    lua_pushboolean(L, st > 0);
    return 1;
}

/* ai:relations() -> { { entity =, respect =, emotion =, awareness = [, unlimited = true] }, ... }: the senses'
 * relation table (script_api_ai.h, sh_ai_relation) in the engine's order (most hostile first) with the demon's
 * awareness of each entity. nil when the table cannot be read. */
static int l_relations(lua_State *L)
{
    sh_ai_relation rows[SH_AI_REL_MAX];
    void *ai;
    int n, i, k = 0;
    NEED_OP(L, relations, "relations");
    ai = self_ai(L, "relations", NULL);
    if (!ai) { lua_pushnil(L); return 1; }
    n = g_engine->relations(ai, rows, SH_AI_REL_MAX);
    if (n < 0) { lua_pushnil(L); return 1; }
    lua_createtable(L, n, 0);
    for (i = 0; i < n; i++) {
        const char *respect = sh_ai_respect_name(rows[i].respect), *emotion = sh_ai_emotion_name(rows[i].emotion);
        const char *aware = g_engine->awareness ? sh_ai_awareness_name(g_engine->awareness(ai, rows[i].entity)) : NULL;
        sh_script_handle h = g_engine->handle_of(rows[i].entity);
        if (!h || !respect || !emotion) continue;
        lua_createtable(L, 0, 5);
        sh_script_push_entity(L, h); lua_setfield(L, -2, "entity");
        lua_pushstring(L, respect); lua_setfield(L, -2, "respect");
        lua_pushstring(L, emotion); lua_setfield(L, -2, "emotion");
        lua_pushstring(L, aware ? aware : "unaware"); lua_setfield(L, -2, "awareness");
        if (rows[i].unlimited) { lua_pushboolean(L, 1); lua_setfield(L, -2, "unlimited"); }
        if (rows[i].player_life) { lua_pushinteger(L, rows[i].player_life); lua_setfield(L, -2, "life"); }
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

/* e:off_limits() -> true when the engine marks the actor (a demon, a player, a bot) off-limits to the demons around
 * it (a sync interaction's instigator), false when not; nil when the entity is no actor or is gone. */
static int l_off_limits(lua_State *L)
{
    uint64_t h = sh_script_check_entity(L, 1, "off_limits");
    void *ent;
    int st;
    NEED_OP(L, off_limits, "off_limits");
    ent = h ? g_engine->entity((sh_script_handle)h) : NULL;
    st = ent ? g_engine->off_limits(ent) : -1;
    if (st < 0) { lua_pushnil(L); return 1; }
    lua_pushboolean(L, st == 1);
    return 1;
}

void sh_script_ai_spawned(void *ent)
{
    if (!ent || !g_engine || !g_engine->gore_init || !g_engine->is_ai || !g_engine->is_ai(ent)) return;
    (void)g_engine->gore_init(ent);
}

#include "script_api_ai.gen.h"

int sh_script_ai_register(void)
{
    static int done;
    if (done) return 0;
    done = 1;
    sh_script_api_on_spawn(sh_script_ai_spawned);
    sh_script_api_on_frame(force_via_step);
    sh_script_api_on_frame(anim_wait_step);
    sh_script_api_add_closer(end_pursuits);
    sh_script_api_add_closer(sh_wound_spheres_close);
    sh_script_handles_on_gone(actor_gone);
    return sh_script_api_add_rows(k_api_ai, K_API_AI_COUNT) ? (int)K_API_AI_COUNT : 0;
}
