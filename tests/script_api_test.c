/* script_api_test.c -- the entity, animation, world and time calls of mod scripts (src/backend/script/script_api_*.c)
 * against a fake engine: an in-memory world of entities, the runtime and the hooks' handle table. It covers reads and
 * writes, refusals, spawn, traces, animation requests, view angles, now(), and tint and glow. */
#include "../src/backend/script/api/player/script_api_player.h"
#include "heap_out.h"
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"

#include "script/script_hooks.h"
#include "script/script_api_common.h"
#include "script/animation_sample.h"
#include "script/api/ai/script_api_ai.h"
#include "script/api/entity/script_api_tint.h"   /* glow's default strength */

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

#define SALT "apitest1"

/* ------------------------------------------------------------ the source */

static char g_text[16384];

static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    (void)ctx;
    if (strcmp(salt, SALT)) return 0;
    fn(fnctx, "main.lua");
    return 1;
}

static int src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx;
    if (strcmp(salt, SALT) || _stricmp(rel, "main.lua")) return 0;
    *len = strlen(g_text);
    *text = (char *)malloc(*len + 1);
    memcpy(*text, g_text, *len + 1);
    return 1;
}

static void src_release(void *ctx, char *text) { (void)ctx; free(text); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_release };

/* ------------------------------------------------------------- the world */

typedef struct fent {
    uint32_t id;
    int      kind;
    int      alive;          /* 0: removed (the lookup does not find it) */
    float    pos[3], ax[9], vel[3];
    float    cur, max;
    char     def[128];
    char     node[2048];
    float    view[3];        /* a player's pitch, yaw, roll */
} fent;

#define ENTS 1024
static fent g_ents[ENTS];
static int g_nents;
static int g_ms;
static int pose_sets, pose_clears;
static int pose_room;
static int pose_tick = 35, snapshot_calls;
static int native_binds, native_publishes, native_unbinds;
static size_t native_last_role_count[4];
static void *f_pose_bind(void *const *ents, size_t nroles) {
    (void)ents; (void)nroles;
    native_binds++;
    return (void *)(uintptr_t)0x505E;
}
static int f_pose_publish(void *group, size_t role_idx, const struct sh_pose_driver *drivers, size_t count) {
    (void)drivers;
    if (group != (void *)(uintptr_t)0x505E || role_idx >= 4) return 0;
    native_publishes++;
    native_last_role_count[role_idx] = count;
    return 1;
}
static void f_pose_unbind(void *group) {
    if (group == (void *)(uintptr_t)0x505E) native_unbinds++;
}
static int f_pose_room(void *ent) { (void)ent; return pose_room; }
static int f_joint_snapshot(void *ent, const int *joints, size_t count, float *out, int *ticks)
{
    static const float pose[12] = {0,-1,0,3, 1,0,0,4, 0,0,1,5};
    snapshot_calls++;
    if (!ent || !count || pose_tick < 0) return 0;
    if (count <= 2 && (joints[0] != 7 || (count == 2 && joints[1] != 8))) return 0;
    for (size_t i = 0; i < count; i++) {
        memcpy(out + i * 12, pose, sizeof pose);
        if (i == 1) out[i * 12 + 3] += 5.f;
    }
    *ticks = pose_tick;
    return 1;
}
static float pose_xyz[3], pose_angles[3];
static char g_events[8192];       /* "name(args);" of every event, in order */
static float g_wall_x = 100.0f;   /* the trace's world: a wall at x = 100 */
static uint32_t g_wall_id;         /* the entity standing in the wall, or NONE for the world */

enum { E_AI = 0, E_STOCK_AI, E_PLAYER, E_PROP, E_FAR, E_WALL };

static void yaw_axis(float yaw, float ax[9])
{
    double r = yaw * 3.14159265358979323846 / 180.0;
    memset(ax, 0, 9 * sizeof(float));
    ax[0] = (float)cos(r); ax[1] = (float)sin(r);
    ax[3] = -(float)sin(r); ax[4] = (float)cos(r);
    ax[8] = 1;
}

static fent *add_ent(int kind, const char *def, float x, float y, float z)
{
    fent *e = &g_ents[g_nents];
    memset(e, 0, sizeof *e);
    e->id = 0x10000u + (uint32_t)g_nents * 7u;
    e->kind = kind;
    e->alive = 1;
    e->pos[0] = x; e->pos[1] = y; e->pos[2] = z;
    yaw_axis(0, e->ax);
    strcpy_s(e->def, sizeof e->def, def);
    g_nents++;
    return e;
}

static fent *by_id(uint32_t id)
{
    int i;
    for (i = 0; i < g_nents; i++) if (g_ents[i].id == id && g_ents[i].alive) return &g_ents[i];
    return NULL;
}

static void *f_resolve(uint32_t id) { return by_id(id); }
static uint32_t f_spawn_id(void *ent) { return ent ? ((fent *)ent)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int g_room_used;   /* entity slots the rest of the game holds, past the fake's own */
static int g_slot_scans;
static int f_slots(void) { g_slot_scans++; return g_nents + g_room_used; }
static uint32_t f_slot_spawn_id(int n)
{
    if (n >= g_nents && n < g_nents + g_room_used) return 0x7000000u + (uint32_t)n;   /* the game's own entities */
    return n >= 0 && n < g_nents && g_ents[n].alive ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE;
}
static int f_kind(void *ent) { return ent ? ((fent *)ent)->kind : SH_SCRIPT_KIND_GONE; }
static int f_origin(void *ent, float out[3]) { memcpy(out, ((fent *)ent)->pos, 12); return 1; }
static int f_axis(void *ent, float out[9]) { memcpy(out, ((fent *)ent)->ax, 36); return 1; }
static int f_place(void *ent, const float *o, const float *a)
{
    if (o) memcpy(((fent *)ent)->pos, o, 12);
    if (a) memcpy(((fent *)ent)->ax, a, 36);
    return 1;
}
static int f_def_name(void *ent, char *out, size_t cap) { strcpy_s(out, cap, ((fent *)ent)->def); return 1; }

static int f_event(void *ent, const char *name, const sh_script_earg *a, int n, sh_script_earg *ret, int post)
{
    fent *e = (fent *)ent;
    char line[256];
    int i;
    size_t off;
    off = (size_t)_snprintf_s(line, sizeof line, _TRUNCATE, "%s%s(", post ? "post " : "", name);
    for (i = 0; i < n && off < sizeof line; i++) {
        const char *sep = i ? "," : "";
        switch (a[i].type) {
        case 'i': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%d", sep, a[i].i); break;
        case 'f': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%g", sep, a[i].f); break;
        case 'v': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%g %g %g", sep, a[i].v[0], a[i].v[1], a[i].v[2]); break;
        case 's': case '1': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s'%s'", sep, a[i].s); break;
        case 'd': off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s%s", sep, (const char *)a[i].p); break;
        default: off += _snprintf_s(line + off, sizeof line - off, _TRUNCATE, "%s?", sep); break;
        }
    }
    strcat_s(line, sizeof line, ");");
    strcat_s(g_events, sizeof g_events, line);
    if (ret) memset(ret, 0, sizeof *ret);
    if (!strcmp(name, "getJointHandle") && ret) {
        ret->type='i';
        if (!strcmp(a[0].s,"body")) ret->i=7;
        else if (!strcmp(a[0].s,"jaw")) ret->i=8;
        else if (a[0].s[0]=='j' && atoi(a[0].s+1) >= 1 && atoi(a[0].s+1) <= 200) ret->i = atoi(a[0].s+1);
        else ret->i=-1;
    } else if (!strcmp(name, "getJointPos") && ret) {
        ret->type='v'; ret->v[0]=8.f; ret->v[1]=11.f; ret->v[2]=15.f;
    } else if (!strcmp(name, "getJointAngle") && ret) {
        ret->type='v'; ret->v[0]=20.f; ret->v[1]=95.f; ret->v[2]=-15.f;
    } else if (!strcmp(name, "setJointPos") || !strcmp(name, "setJointAngle")) {
        CHECK(a[0].i==7 || a[0].i==8);
        if (a[1].i==0) pose_clears++;
        else {
            CHECK(a[1].i==4);
            pose_sets++;
            if (!strcmp(name,"setJointPos")) {
                CHECK(a[2].type=='v');
                memcpy(pose_xyz,a[2].v,sizeof pose_xyz);
            } else {
                CHECK(a[2].type=='a');
                memcpy(pose_angles,a[2].v,sizeof pose_angles);
            }
        }
    }
    if (!strcmp(name, "getLinearVelocity") && ret) { ret->type = 'v'; memcpy(ret->v, e->vel, 12); }
    else if (!strcmp(name, "setLinearVelocity")) memcpy(e->vel, a[0].v, 12);
    else if (!strcmp(name, "getPlayerHealth") && ret && e->kind == SH_SCRIPT_KIND_PLAYER) { ret->type = 'f'; ret->f = e->cur; }
    else if (!strcmp(name, "getPlayerMaxHealth") && ret && e->kind == SH_SCRIPT_KIND_PLAYER) { ret->type = 'f'; ret->f = e->max; }
    else if (!strcmp(name, "increaseHealth")) { e->cur += a[0].f; if (e->cur > e->max) e->cur = e->max; }
    else if (!strcmp(name, "getViewAngles") && ret) { ret->type = 'v'; memcpy(ret->v, e->view, 12); }
    else if (!strcmp(name, "getViewPos") && ret) { ret->type = 'v'; memcpy(ret->v, e->pos, 12); ret->v[2] += 64; }
    else if (!strcmp(name, "animState_IsFinished") && ret) { ret->type = 'i'; ret->i = !strcmp(a[1].s, e->node); }
    else if (!strcmp(name, "remove")) e->alive = 0;
    return 1;
}

static int f_ai_health(void *ai, float *cur, float *max)
{
    fent *e = (fent *)ai;
    if (e->kind != SH_SCRIPT_KIND_AI) return 0;
    *cur = e->cur; *max = e->max;
    return 1;
}
static int f_ai_heal(void *ai, float amount) { fent *e = (fent *)ai; e->cur += amount; if (e->cur > e->max) e->cur = e->max; return 1; }
static int f_ai_set_health(void *ai, float v) { ((fent *)ai)->cur = v; return 1; }
static char *f_anim_node(void *ai)
{
    fent *e = (fent *)ai;
    if (e->kind != SH_SCRIPT_KIND_AI || !e->node[0]) return NULL;
    return _strdup(e->node);
}

static void *f_spawn(const char *def, const float o[3], float yaw, const char **why)
{
    fent *e;
    const char *names[1];
    *why = NULL;
    if (strstr(def, "missing")) { *why = "it is not an entityDef of this mod's build"; return NULL; }
    e = add_ent(SH_SCRIPT_KIND_OTHER, def, o[0], o[1], o[2]);
    yaw_axis(yaw, e->ax);
    names[0] = def;
    sh_script_hooks_record(e->id, names, 1, NULL);   /* the spawn subscriber */
    return e;
}

static int f_trace(const float a[3], const float b[3], uint32_t ignore, sh_script_trace *t)
{
    memset(t, 0, sizeof *t);
    t->fraction = 1;
    memcpy(t->end, b, 12);
    t->hit_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    if (a[0] < g_wall_x && b[0] >= g_wall_x && fabsf(a[1]) < 50 && !(g_wall_id != SH_SCRIPT_SPAWN_ID_NONE && ignore == g_wall_id)) {
        t->fraction = (g_wall_x - a[0]) / (b[0] - a[0]);
        t->end[0] = g_wall_x;
        t->normal[0] = -1;
        t->hit_spawn_id = g_wall_id;
    }
    return 1;
}

static int f_time(int *ms) { *ms = g_ms; return 1; }

/* The game's render parm decls (the fake's decl is its name). A type or name it does not know is not found;
 * g_missing_parm names one the fake lacks. */
static const char *g_missing_parm;
static void *f_decl(const char *type, const char *name)
{
    static const char *const parms[] = { "color", "bloomcolor", "highlightcolor" };
    size_t i;
    if (strcmp(type, "renderParm") || (g_missing_parm && !strcmp(g_missing_parm, name))) return NULL;
    for (i = 0; i < sizeof parms / sizeof parms[0]; i++) if (!strcmp(parms[i], name)) return (void *)parms[i];
    return NULL;
}

/* The floor for ground_below: z 0 everywhere, a slope too steep to stand on
 * past x 1000, nothing at all below x -1000. */
static int g_floor_traces;
static int floor_trace(const float a[3], const float b[3], uint32_t ignore, sh_script_trace *t)
{
    (void)ignore;
    g_floor_traces++;
    memset(t, 0, sizeof *t);
    t->fraction = 1;
    memcpy(t->end, b, 12);
    t->hit_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    if (a[0] < -1000 || !(a[2] >= 0 && b[2] < 0)) return 1;
    t->fraction = a[2] / (a[2] - b[2]);
    t->end[2] = 0;
    t->hit_spawn_id = SH_SCRIPT_SPAWN_ID_WORLD;
    if (a[0] > 1000) { t->normal[0] = 0.8f; t->normal[2] = 0.6f; }
    else t->normal[2] = 1;
    return 1;
}
static int f_ground(const float pos[3], float out[3]) { return sh_script_api_ground_trace(floor_trace, pos, out); }
static int g_difficulty = 2;
static int f_difficulty(int *level) { if (g_difficulty < 0) return 0; *level = g_difficulty; return 1; }

static const sh_script_engine k_engine = {
    f_resolve, f_spawn_id, f_slots, f_slot_spawn_id, f_kind, f_origin, f_axis, f_place, f_def_name, f_event,
    f_ai_health, f_ai_heal, f_ai_set_health, f_anim_node, f_spawn, f_trace, f_time, f_ground, f_difficulty
};

/* The AI calls' engine seam, as far as a demon's animation needs it: the
 * park answers yes and each command reaches the same event log. */
static int ai_park(void *ai) { (void)ai; return 1; }
static int ai_event(void *ent, int ev, const sh_ai_arg *args, int n, double *ret)
{
    sh_script_earg a[SH_SCRIPT_EVENT_ARGS];
    int i;
    for (i = 0; i < n && i < SH_SCRIPT_EVENT_ARGS; i++) {
        if (args[i].type == 's' || args[i].type == '1') a[i] = sh_script_earg_text(args[i].type, args[i].s);
        else if (args[i].type == 'f') a[i] = sh_script_earg_float(args[i].f);
        else a[i] = sh_script_earg_int(args[i].i);
    }
    if (ret) *ret = 0;
    return f_event(ent, SH_AI_EVENTS[ev].name, a, n, NULL, 0);
}
static const sh_script_ai_engine k_ai_engine = {
    NULL, NULL, NULL, NULL, NULL, ai_event, ai_park, NULL, NULL, NULL, NULL, NULL, NULL
};

/* the handle table's resolver: a removed entity is gone */
static void *h_resolve(uint32_t id) { return by_id(id); }

/* ------------------------------------------------------------ the tests */

/* test only: ent(n) is the entity at index n of the world (as a hook hands it over) */
static int t_ent(lua_State *L)
{
    int n = (int)luaL_checkinteger(L, 1);
    sh_script_handle h;
    if (n < 0 || n >= g_nents) return 0;
    h = sh_script_handles_find(g_ents[n].id, NULL);
    if (!h) h = sh_script_handles_ref(g_ents[n].id);
    sh_script_push_entity(L, h);
    return 1;
}

static char g_log[65536];
static void log_cat(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) { strcat_s(g_log, sizeof g_log, line); strcat_s(g_log, sizeof g_log, "\n"); }
}
static const char *log_now(void)
{
    g_log[0] = 0;
    sh_script_log_read(SALT, log_cat, NULL);
    return g_log;
}
static char g_stop[4096];
static const char *stop_now(void)
{
    g_stop[0] = 0;
    HOS(g_stop, sh_script_stop_line_dup(SALT));
    return g_stop;
}

/* A fresh world and one mod running `body`; the mod's entities are recorded
 * and the first frame delivers their spawns. */
static void world(void)
{
    const char *names[2];
    g_nents = 0;
    g_events[0] = 0;
    g_ms = 5000;
    g_wall_id = SH_SCRIPT_SPAWN_ID_NONE;
    {
        fent *a = add_ent(SH_SCRIPT_KIND_AI, "mods/" SALT "/ai/brute", 0, 0, 0);
        a->cur = 100; a->max = 150;
        strcpy_s(a->node, sizeof a->node, "combat/idle");
        a->vel[0] = 5;
    }
    { fent *s = add_ent(SH_SCRIPT_KIND_AI, "ai/demon/imp", 300, 0, 0); s->cur = 50; s->max = 60; }
    { fent *p = add_ent(SH_SCRIPT_KIND_PLAYER, "player/sp", 0, 200, 0); p->cur = 40; p->max = 100; p->view[1] = -90; }
    add_ent(SH_SCRIPT_KIND_OTHER, "mods/" SALT "/props/crate", 30, 40, 0);
    add_ent(SH_SCRIPT_KIND_OTHER, "decor/far", 5000, 0, 0);
    { fent *w = add_ent(SH_SCRIPT_KIND_OTHER, "decor/wall", 100, 0, 0); g_wall_id = w->id; }
    (void)names;
}

static void run(const char *body)
{
    sh_script_mod_desc d;
    const char *names[1];
    int i;
    sh_script_map_end();
    world();
    strcpy_s(g_text, sizeof g_text, body);
    d.salt = SALT;
    d.name = "Api Test";
    sh_script_map_start(&d, 1, &g_src, 3, 5.0);
    for (i = 0; i < g_nents; i++) {
        names[0] = g_ents[i].def;
        sh_script_hooks_record(g_ents[i].id, names, 1, NULL);
    }
    sh_script_api_frame();
    sh_script_tick(5.0, 0.016);
}

static void frame(int ms)
{
    g_ms += ms;
    sh_script_api_frame();
    sh_script_tick(g_ms / 1000.0, ms / 1000.0);
}

static int has(const char *hay, const char *needle)
{
    int ok = strstr(hay, needle) != NULL;
    if (!ok) printf("  missing: %s\n  in: %s\n", needle, hay);
    return ok;
}

static void test_reads(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local p = self:position(); print('pos', p.x, p.y, p.z)\n"
        "  print('yaw', self:yaw())\n"
        "  local a = self:axis(); print('fwd', a.forward.x, a.left.y, a.up.z)\n"
        "  local v = self:velocity(); print('vel', v.x)\n"
        "  print('health', self:health(), ent(1):health(), ent(2):health(), ent(3):health())\n"
        "  print('maximum', self:max_health(), ent(1):max_health(), ent(2):max_health(), ent(3):max_health())\n"
        "  print('alive', self:alive(), ent(3):alive())\n"
        "  print('def', self:definition(), ent(1):definition(), ent(3):definition())\n"
        "  print('dist', self:distance(ent(2)), self:distance({x = 3, y = 4, z = 0}), self:distance({3, 4, 0}))\n"
        "  print('player', self:is_player(), ent(2):is_player())\n"
        "  print('players', #player.all(), player.all()[1] == ent(2))\n"
        "  print('same', ent(1) == ent(1))\n"
        "  print('now', now())\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "pos\t0.0\t0.0\t0.0"));
    CHECK(has(g_log, "yaw\t0.0"));
    CHECK(has(g_log, "fwd\t1.0\t1.0\t1.0"));
    CHECK(has(g_log, "vel\t5.0"));
    CHECK(has(g_log, "health\t100.0\t50.0\t40.0\tnil"));
    CHECK(has(g_log, "maximum\t150.0\t60.0\t100.0\tnil"));
    CHECK(has(g_log, "alive\ttrue\ttrue"));
    CHECK(has(g_log, "def\tai/brute\tai/demon/imp\tprops/crate"));
    CHECK(has(g_log, "dist\t200.0\t5.0\t5.0"));
    CHECK(has(g_log, "player\tfalse\ttrue"));
    CHECK(has(g_log, "players\t1\ttrue"));
    CHECK(has(g_log, "same\ttrue"));
    CHECK(has(g_log, "now\t5.0"));
}

static void test_writes(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  self:set_position({x = 10, y = 20, z = 30}); local p = self:position(); print('moved', p.x, p.y, p.z)\n"
        "  self:set_yaw(90); print('turned', math.floor(self:yaw() + 0.5))\n"
        "  self:set_velocity({1, 2, 3}); print('pushed', self:velocity().z)\n"
        "  self:set_health(140); print('healed', self:health())\n"
        "  self:set_health(500); print('capped', self:health())\n"
        "  self:set_health(20); print('lowered', self:health())\n"
        "  ent(2):set_health(70); print('player healed', ent(2):health())\n"
        "  ent(3):set_position({x = 1, y = 1, z = 1}); print('prop moved', ent(3):position().x)\n"
        "  ent(3):remove()\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "moved\t10.0\t20.0\t30.0"));
    CHECK(has(g_log, "turned\t90"));
    CHECK(has(g_log, "pushed\t3.0"));
    CHECK(has(g_log, "healed\t140.0"));
    CHECK(has(g_log, "capped\t150.0"));
    CHECK(has(g_log, "lowered\t20.0"));
    CHECK(has(g_log, "player healed\t70.0"));
    CHECK(has(g_log, "prop moved\t1.0"));
    CHECK(has(g_events, "setLinearVelocity(1 2 3);"));
    CHECK(has(g_events, "increaseHealth(30);"));
    CHECK(has(g_events, "post remove();"));
    /* the prop is gone next frame: its calls answer nil, alive answers false */
    run("api = 1\n"
        "local crate\n"
        "on.spawn('props/crate', function(self) crate = self; self:remove() end)\n"
        "on.think('ai/brute', function(self)\n"
        "  if crate then print('after', crate:position(), crate:health(), crate:alive(), crate:distance(self)); crate = nil end\n"
        "end)\n");
    frame(16);
    frame(16);
    CHECK(has(log_now(), "after\tnil\tnil\tfalse\tnil"));
}

static void refused(const char *body, const char *line, const char *words)
{
    char want[256];
    run(body);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_STOPPED);
    _snprintf_s(want, sizeof want, _TRUNCATE, "Script stopped: Api Test, scripts\\main.lua line %s: ", line);
    CHECK(has(stop_now(), want));
    CHECK(has(g_stop, words));
}

static int tilted_body_axis(void *ent, float out[9])
{
    const float slope[9] = {1,0,0, 0,.8f,.6f, 0,-.6f,.8f};
    (void)ent;
    memcpy(out, slope, sizeof slope);
    return 1;
}

static void test_face_body(void)
{
    sh_script_engine with = k_engine;
    with.body_axis = f_axis;
    sh_script_api_set_engine(&with);
    run("api = 1\non.spawn('ai/brute', function(self)\n"
        "  local p = ent(2); p:set_position({0,100,0})\n"
        "  assert(self:face_body(p)); assert(math.abs(self:yaw()-6.340192) < .001)\n"
        "  assert(not self:face_body(p,1,90)); assert(self:face_body(p,1,45))\n"
        "  assert(math.abs(self:yaw()-90) < .001)\n"
        "  assert(not self:face_body({0,0,5})); assert(not self:face_body(self))\n"
        "  self:set_yaw(0); assert(not self:face_body({-100,0,0},.5))\n"
        "  assert(self:face_body({-100,.01,0},1)); assert(self:yaw() > 179.9)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(g_ents[0].pos[0] == 0 && g_ents[0].vel[0] == 5 && !strcmp(g_ents[0].node, "combat/idle"));
    with.body_axis = tilted_body_axis;
    sh_script_api_set_engine(&with);
    run("api = 1\non.spawn('ai/brute', function(self)\n"
        "  assert(not self:face_body({0,-60,80},1))\n"
        "  assert(self:face_body({0,80,60},1))\n"
        "  local a=self:axis(); assert(math.abs(a.forward.y-.8)<.0001 and math.abs(a.forward.z-.6)<.0001)\n"
        "  assert(math.abs(a.up.z-.8)<.0001 and math.abs(a.up.y+.6)<.0001 and math.abs(a.left.x+1)<.0001)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(!g_events[0]);
    refused("api = 1\non.spawn('ai/brute', function(self)\n self:face_body(ent(1),0/0)\nend)",
            "3", "ordinary number");
    refused("api = 1\non.spawn('ai/brute', function(self)\n self:face_body(ent(1),1,1/0)\nend)",
            "3", "ordinary number");
    refused("api = 1\non.spawn('ai/brute', function(self)\n self:face_body(ent(1),1.1)\nend)",
            "3", "between 0 and 1");
    sh_script_api_set_engine(&k_engine);
}

/* A script is the map's logic: it changes any entity, not only its mod's. */
static void test_any_entity(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local imp = ent(1)\n"
        "  imp:set_position({x = 7, y = 8, z = 9})\n"
        "  imp:set_health(10)\n"
        "  local p = imp:position()\n"
        "  print('stock moved', p.x, p.y, p.z, imp:health())\n"
        "  ent(4):remove()\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "stock moved\t7.0\t8.0\t9.0\t10.0"));
    CHECK(has(g_events, "post remove();"));
}

static void test_refusals(void)
{
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:set_position(nil)\nend)\n",
            "3", "\"set_position\" needs the new position (a position with x, y and z), got nothing");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:set_position({x = 1, y = 'up'})\nend)\n",
            "3", "one of them is missing or not a number");
    refused("api = 1\non.spawn('ai/brute', function(self)\n\n  self:set_health(0)\nend)\n",
            "4", "\"set_health\" cannot take health to 0; kill with damage(...) so the death plays");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(2):set_health(10)\nend)\n",
            "3", "\"set_health\" can only heal a player");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(3):set_health(10)\nend)\n",
            "3", "\"set_health\" was given an entity that has no health");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:distance('ai/imp')\nend)\n",
            "3", "\"distance\" needs what to measure to (an entity, or a position with x, y and z), got text");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:position(5)\n  print(5):position()\nend)\n",
            "4", "");   /* a method on nothing: the runtime's own wording */
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:animation_event('DEST_BLEND_END')\nend)\n",
            "3", "\"animation_event\" knows DEST_BLEND_START, DEST_REACHED, VIA_BLEND_IN_START, VIA_BLEND_OUT_START and FINISHED, not \"DEST_BLEND_END\"");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  self:set_yaw(0/0)\nend)\n",
            "3", "\"set_yaw\" needs the new facing in degrees as an ordinary number");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  pos()\nend)\n",
            "3", "");
}

static void test_spawn(void)
{
    run("api = 1\n"
        "on.map_start(function()\n"
        "  local c = entity.spawn('props/crate', {x = 7, y = 8, z = 9}, 90)\n"
        "  print('spawned', c ~= nil, c:position().x, math.floor(c:yaw() + 0.5), c:definition())\n"
        "  c:set_position({x = 1, y = 1, z = 1}); print('own', c:position().x)\n"
        "end)\n"
        "on.spawn('props/crate', function(self) print('spawn handler', self:definition()) end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "spawned\ttrue\t7.0\t90\tprops/crate"));
    CHECK(has(g_log, "own\t1.0"));
    frame(16);
    CHECK(has(log_now(), "spawn handler\tprops/crate"));
    /* another mod's content and game content are refused before the engine */
    refused("api = 1\non.map_start(function()\n  entity.spawn('mods/othermod/x', {0, 0, 0})\nend)\n",
            "3", "\"spawn\" can only use this mod's own content; \"mods/othermod/x\" belongs to another mod");
    refused("api = 1\non.map_start(function()\n  entity.spawn('props/missing', {0, 0, 0})\nend)\n",
            "3", "\"spawn\" could not spawn \"props/missing\": it is not an entityDef of this mod's build");
    /* no count or rate of its own: 200 in one call, 400 alive */
    run("api = 1\n"
        "local n = 0\n"
        "every(1.5, function() for i = 1, 200 do if entity.spawn('props/crate', {i, 0, 0}) then n = n + 1 end end; print('n', n) end)\n");
    frame(1600);
    frame(1600);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "n\t400"));
    /* the game's own entity table is the only bound: it is nearly full */
    g_room_used = 16382 - 256;
    frame(1600);
    CHECK(sh_script_status(SALT) == SH_SCRIPT_STOPPED);
    CHECK(has(stop_now(), "\"spawn\" cannot add an entity now: the game holds at most 16382 entities at once and nearly "
                          "all are in use; remove some first"));
    g_room_used = 0;
}

static void test_world(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local near = physics.entities_near(self, 260)\n"
        "  local d = {}\n"
        "  for i, e in ipairs(near) do d[i] = e:definition() end\n"
        "  print('near', #near, table.concat(d, ' '))\n"
        "  print('none', #physics.entities_near({x = -9000, y = 0, z = 0}, 10))\n"
        "  local hit = physics.trace({x = 0, y = 0, z = 0}, {x = 200, y = 0, z = 0})\n"
        "  print('hit', hit.position.x, hit.normal.x, hit.fraction, hit.entity:definition())\n"
        "  print('miss', physics.trace({x = 0, y = 0, z = 0}, {x = 50, y = 0, z = 0}))\n"
        "  print('beside', physics.trace({x = 0, y = 60, z = 0}, {x = 200, y = 60, z = 0}))\n"
        "  local thick = physics.trace({x = 0, y = 60, z = 0}, {x = 200, y = 60, z = 0}, {radius=20})\n"
        "  print('thick', thick and thick.position.x, thick and thick.position.y)\n"
        "  print('ignored', physics.trace({x = 0, y = 0, z = 0}, {x = 200, y = 0, z = 0}, {ignore=ent(5)}))\n"
        "  print('from entity', physics.trace(self, {x = 200, y = 0, z = 0}).position.x)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "near\t4\tai/brute props/crate decor/wall player/sp"));
    CHECK(has(g_log, "none\t0"));
    CHECK(has(g_log, "hit\t100.0\t-1.0\t0.5\tdecor/wall"));
    CHECK(has(g_log, "miss\tnil"));
    CHECK(has(g_log, "beside\tnil"));
    CHECK(has(g_log, "thick\t100.0\t60.0"));
    CHECK(has(g_log, "ignored\tnil"));
    CHECK(has(g_log, "from entity\t100.0"));
    refused("api = 1\non.spawn('ai/brute', function(self)\n  physics.trace(self, self, {radius=-1})\nend)\n",
            "3", "\"trace\" needs a radius of 0 or more, got -1");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  physics.entities_near(self)\nend)\n",
            "3", "\"entities_near\" needs the radius as a number, got nothing");
}

/* ground_below: the trace straight down, a flat enough surface only;
 * difficulty: the engine's value, nil when it cannot be read. */
static void test_ground_and_difficulty(void)
{
    float pos[3] = { 10, 20, 300 }, out[3];
    printf("-- ground_below and difficulty\n");
    g_floor_traces = 0;
    CHECK(sh_script_api_ground_trace(floor_trace, pos, out) == 1 && out[0] == 10 && out[1] == 20 && out[2] == 0);
    CHECK(g_floor_traces == 1);
    pos[2] = -10;    /* just under the floor: the trace starts SH_SCRIPT_GROUND_ABOVE higher and finds it */
    CHECK(sh_script_api_ground_trace(floor_trace, pos, out) == 1 && out[2] == 0);
    pos[0] = 2000; pos[2] = 50;
    CHECK(sh_script_api_ground_trace(floor_trace, pos, out) == 0);   /* too steep */
    pos[0] = -2000;
    CHECK(sh_script_api_ground_trace(floor_trace, pos, out) == 0);   /* nothing below */
    CHECK(sh_script_api_ground_trace(NULL, pos, out) == 0);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local g = physics.ground_below({x = 5, y = 6, z = 100})\n"
        "  print('ground', g.x, g.y, g.z)\n"
        "  print('steep', physics.ground_below({x = 1500, y = 0, z = 100}))\n"
        "  print('under self', physics.ground_below(self).z)\n"
        "  print('difficulty', game.difficulty())\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "ground\t5.0\t6.0\t0.0"));
    CHECK(has(g_log, "steep\tnil"));
    CHECK(has(g_log, "under self\t0.0"));
    CHECK(has(g_log, "difficulty\t2"));
    /* notes: no listener in this build, so noting() is false and note() does nothing */
    run("api = 1\non.spawn('ai/brute', function(self) physics.note('a line') print('noting', physics.noting()) end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "noting\tfalse"));
    g_difficulty = -1;
    run("api = 1\non.spawn('ai/brute', function(self) print('unread', game.difficulty()) end)\n");
    CHECK(has(log_now(), "unread\tnil"));
    g_difficulty = 2;
    refused("api = 1\non.spawn('ai/brute', function(self)\n  game.difficulty(1)\nend)\n",
            "3", "\"game.difficulty\" takes no values; call it as game.difficulty()");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  physics.ground_below(5)\nend)\n",
            "3", "\"ground_below\" needs the position to look under");
}

static void test_animation(void)
{
    fent *ai;
    run("api = 1\n"
        "local brute\n"
        "on.spawn('ai/brute', function(self)\n"
        "  brute = self\n"
        "  print('current', self:current_animation(), ent(3):current_animation())\n"
        "  self:animation_state('melee', 'combat/windup')\n"
        "  print('requested', self:animation_event('DEST_BLEND_START'), self:animation_finished())\n"
        "end)\n"
        "on.think('ai/brute', function(self)\n"
        "  print('frame', self:current_animation(), self:animation_event('VIA_BLEND_IN_START'), self:animation_event('AWCMD_EVENT_VIA_BLEND_OUT_START'),\n"
        "        self:animation_event('dest_reached'), self:animation_event('FINISHED'), self:animation_finished())\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "current\tcombat/idle\tnil"));
    CHECK(has(g_log, "requested\tfalse\tfalse"));
    CHECK(has(g_events, "setScriptAbort(0,0);setScriptAbortFlags(0,0);ssaction_ChangeAnimStateVia(0,'combat/melee','combat/windup',0);"));
    ai = &g_ents[E_AI];
    /* the web goes through the via node to the destination, then on */
    strcpy_s(ai->node, sizeof ai->node, "combat/windup");
    frame(16);
    CHECK(has(log_now(), "frame\tcombat/windup\ttrue\tfalse\tfalse\tfalse\tfalse"));
    strcpy_s(ai->node, sizeof ai->node, "combat/melee");
    frame(16);
    CHECK(has(log_now(), "frame\tcombat/melee\ttrue\ttrue\ttrue\tfalse\tfalse"));
    strcpy_s(ai->node, sizeof ai->node, "combat/idle");
    sh_script_api_frame();   /* observed between the script's looks */
    strcpy_s(ai->node, sizeof ai->node, "combat/melee");
    frame(16);
    CHECK(has(log_now(), "frame\tcombat/melee\ttrue\ttrue\ttrue\ttrue\ttrue"));
    {
        /* a node name of any length the animWeb gives it is reported whole */
        char want[1600];
        memset(ai->node, 0, sizeof ai->node);
        strcpy_s(ai->node, sizeof ai->node, "combat/");
        memset(ai->node + 7, 'x', 1500);
        frame(16);
        sprintf_s(want, sizeof want, "frame\t%s\t", ai->node);
        CHECK(has(log_now(), want));
    }

    /* a node the web passes through between two frames of the script still counts */
    run("api = 1\n"
        "on.spawn('ai/brute', function(self) self:force_animation('combat/stagger', 0.2) end)\n"
        "on.think('ai/brute', function(self) print('dest', self:animation_event('DEST_BLEND_START'), self:animation_finished()) end)\n");
    CHECK(has(g_events, "ssaction_ForceAnimState(0,'combat/stagger',200,0);"));
    ai = &g_ents[E_AI];
    strcpy_s(ai->node, sizeof ai->node, "combat/stagger");
    sh_script_api_frame();
    strcpy_s(ai->node, sizeof ai->node, "combat/idle");
    frame(16);
    CHECK(has(log_now(), "dest\ttrue\ttrue"));

    /* other entities use the stock animWeb events */
    run("api = 1\n"
        "on.spawn('props/crate', function(self)\n"
        "  self:animation_state('doors/open')\n"
        "  print('crate finished', self:animation_finished())\n"
        "  self:force_animation('closed', 1)\n"
        "end)\n");
    CHECK(has(g_events, "post changeAnimState('doors','open');"));
    CHECK(has(g_events, "animState_IsFinished('doors','open');"));
    CHECK(has(g_events, "post forceAnimState('','closed',1000);"));
    CHECK(has(log_now(), "crate finished\tfalse"));
}

static void test_view_angle(void)
{
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  print('player aims', math.floor(ent(2):view_angle_to(self) + 0.5))\n"
        "  print('from eyes', math.floor(ent(2):view_angle_to(self, true) + 0.5))\n"
        "  print('facing', math.floor(self:view_angle_to(ent(1)) + 0.5), math.floor(self:view_angle_to({x = 0, y = 10, z = 0}) + 0.5))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "player aims\t0"));
    CHECK(has(g_log, "from eyes\t18"));
    CHECK(has(g_log, "facing\t0\t90"));
}

/* What stops a demon and not a shot (a Blocking Box with Block Demons): a box face at x = 50 the
 * plain trace passes through. */
static int f_trace_demon(const float a[3], const float b[3], uint32_t ignore, sh_script_trace *t)
{
    (void)ignore;
    memset(t, 0, sizeof *t);
    t->fraction = 1.0f;
    t->hit_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    if (a[0] < 50.0f && b[0] > 50.0f) {
        t->fraction = (50.0f - a[0]) / (b[0] - a[0]);
        t->normal[0] = -1;
    }
    return 1;
}

static int f_sweep_body(void *ent, const float to[3], sh_script_trace *hit)
{
    if (f_kind(ent) != SH_SCRIPT_KIND_AI) return 0;
    return f_trace(((fent *)ent)->pos, to, f_spawn_id(ent), hit);
}

static void test_trace_as_demon(void)
{
    sh_script_engine with = k_engine;
    with.trace_as_demon = f_trace_demon;
    with.sweep_body = f_sweep_body;
    sh_script_api_set_engine(&with);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local a, b = {x = 0, y = 0, z = 10}, {x = 200, y = 0, z = 10}\n"
        "  print('shot', physics.trace(a, b).position.x)\n"
        "  assert(self:sweep_body(a).fraction == 1)\n"
        "  local body=self:sweep_body(b); assert(body.fraction < 1 and body.normal.x == -1)\n"
        "  print('demon', physics.trace(a, b, {mask='MASK_DEMON'}).position.x, physics.trace(a, b, {mask='MASK_DEMON'}).normal.x)\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "shot\t100.0"));
    CHECK(has(g_log, "demon\t50.0\t-1.0"));
    refused("api = 1\non.spawn('ai/brute', function(self)\n  physics.trace({x = 0, y = 0, z = 0}, {x = 9, y = 0, z = 0}, {mask='player'})\nend)\n",
            "3", "\"trace\" has no mask named \"player\"");
    sh_script_api_set_engine(&k_engine);
}

/* tint and glow: one lerpRenderParmFrom per parm from the look the entity has to the look it is given. */
static void test_tint(void)
{
    sh_script_engine with = k_engine;
    with.decl = f_decl;
    sh_script_api_set_engine(&with);
    run("api = 1\n"
        "on.spawn('ai/brute', function(self)\n"
        "  print('tinted', ent(1):tint(2, 0.5, 1))\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "tinted\ttrue"));
    /* the instant change is a fade of 1 ms from the entity's own look (color, bloomcolor, highlightcolor) */
    CHECK(has(g_events, "lerpRenderParmFrom(color,1 1 1,1,2 0.5 1,1,1);"
                        "lerpRenderParmFrom(bloomcolor,1 1 1,1,1 1 1,1,1);"
                        "lerpRenderParmFrom(highlightcolor,0 0 0,0,1 -0.5 0,0,1);"));
    /* glow after tint, over two seconds, the tint kept as the target; a later request starts where the fade is */
    run("api = 1\n"
        "local done = false\n"
        "on.spawn('ai/brute', function(self)\n"
        "  local imp = ent(1)\n"
        "  imp:tint(0.5, 0.5, 0.5)\n"
        "  imp:glow(1, 0, 0, 2, 1)\n"
        "end)\n"
        "on.think('ai/brute', function(self)\n"
        "  if now() > 6.9 and not done then\n"
        "    done = true\n"
        "    ent(1):glow(0, 0, 0)\n"
        "  end\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(g_events, "lerpRenderParmFrom(color,1 1 1,1,0.5 0.5 0.5,1,1);"));
    CHECK(has(g_events, "lerpRenderParmFrom(color,1 1 1,1,0.5 0.5 0.5,1,2000);"));
    CHECK(has(g_events, "lerpRenderParmFrom(bloomcolor,1 1 1,1,2 1 1,1,2000);"));
    CHECK(has(g_events, "lerpRenderParmFrom(highlightcolor,0 0 0,0,0.5 -0.5 -0.5,0,2000);"));
    frame(1000);
    frame(1000);
    CHECK(has(g_events, "lerpRenderParmFrom(bloomcolor,2 1 1,1,1 1 1,1,1);"));
    /* no strength: the soft default, the colour times SH_TINT_GLOW_STRENGTH_DEFAULT */
    run("api = 1\non.spawn('ai/brute', function(self)\n  print('soft', ent(1):glow(1, 0, 0))\nend)\n");
    CHECK(has(log_now(), "soft\ttrue"));
    {
        char want[160];
        _snprintf_s(want, sizeof want, _TRUNCATE, "lerpRenderParmFrom(bloomcolor,1 1 1,1,%g 1 1,1,1);",
                    (double)(float)(1.0 + (double)(float)SH_TINT_GLOW_STRENGTH_DEFAULT));
        CHECK(has(g_events, want));
        _snprintf_s(want, sizeof want, _TRUNCATE, "lerpRenderParmFrom(highlightcolor,0 0 0,0,%g 0 0,0,1);",
                    (double)(float)SH_TINT_GLOW_STRENGTH_DEFAULT);
        CHECK(has(g_events, want));
    }
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):glow(1, 1, 1, 0, -2)\nend)\n",
            "3", "\"glow\" needs the strength from 0 to 16, got -2");
    /* wrong arguments: one plain sentence at the calling line, nothing sent */
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):tint(1, 1)\nend)\n",
            "3", "\"tint\" needs the blue as a number");
    CHECK(strstr(g_events, "lerpRenderParmFrom") == NULL);
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):tint(-1, 1, 1)\nend)\n",
            "3", "\"tint\" needs the red from 0 to 16, got -1");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):tint(1, 17, 1)\nend)\n",
            "3", "\"tint\" needs the green from 0 to 16, got 17");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):glow(1, 1, 65)\nend)\n",
            "3", "\"glow\" needs the blue from 0 to 64, got 65");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):glow(1, 1, 1, -1)\nend)\n",
            "3", "\"glow\" needs the seconds to fade over from 0 to 3600, got -1");
    refused("api = 1\non.spawn('ai/brute', function(self)\n  ent(1):glow('red', 1, 1)\nend)\n",
            "3", "\"glow\" needs the red as a number");
    CHECK(strstr(g_events, "lerpRenderParmFrom") == NULL);
    /* a removed entity, a game without the parm, and an engine without decls all answer nil */
    run("api = 1\non.spawn('ai/brute', function(self)\n  local c = ent(4)\n  c:remove()\n  print('gone', c:tint(1, 1, 1))\nend)\n");
    CHECK(has(log_now(), "gone\tnil"));
    CHECK(strstr(g_events, "lerpRenderParmFrom") == NULL);
    g_missing_parm = "highlightcolor";
    run("api = 1\non.spawn('ai/brute', function(self)\n  print('lacking', ent(1):glow(1, 1, 1))\nend)\n");
    CHECK(has(log_now(), "lacking\tnil"));
    CHECK(strstr(g_events, "lerpRenderParmFrom") == NULL);
    g_missing_parm = NULL;
    sh_script_api_set_engine(&k_engine);
    run("api = 1\non.spawn('ai/brute', function(self)\n  print('no decls', ent(1):tint(1, 1, 1))\nend)\n");
    CHECK(has(log_now(), "no decls\tnil"));
}

static uint8_t sample_fields[0x1a8], sample_job[0xc0], sample_outputs[0xb60], sample_commands[4 * 0x68];
static uint8_t sample_clip[0x20];

static int sample_asset_live = 1;

static int fake_live_asset(void *context, const uint8_t *clip, const char *name)
{
    (void)context; (void)name;
    return sample_asset_live && clip == sample_clip;
}

static size_t fake_animation_sample(void *ent, sh_animation_sample *out, size_t capacity)
{
    if (ent != &g_ents[E_AI]) return 0;
    return sh_animation_from_animator(sample_fields, out, capacity, fake_live_asset, NULL);
}

static void test_animation_sample(void)
{
    static const char first[] = "elemental/bank", second[] = "elemental/turn";
    uint8_t *left = sample_commands, *right = left + 0x68, *blend = right + 0x68;
    *(const void **)sample_fields = sample_commands;
    *(const void **)(sample_fields + 0x18) = sample_job;
    *(const void **)(sample_fields + 0x40) = sample_outputs;
    *(const void **)(sample_job + 0x18) = sample_commands;
    *(const void **)(sample_job + 0xb8) = sample_outputs;
    *(int *)(sample_job + 0x7c) = 4;
    *(uint16_t *)(sample_clip + 0x10) = 241;
    *(uint16_t *)(sample_clip + 0x12) = 30;
    *(int *)left = *(int *)right = SH_MD6_LEAF;
    *(const void **)(left + 8) = *(const void **)(right + 8) = sample_clip;
    *(const char **)(left + 0x60) = first;
    *(const char **)(right + 0x60) = second;
    *(int16_t *)(left + 0x2a) = 80;
    *(float *)(left + 0x2c) = .25f;
    *(float *)(left + 0x48) = .75f;
    *(int16_t *)(right + 0x2a) = 61;
    *(float *)(right + 0x48) = .25f;
    *(int *)blend = SH_MD6_BLEND;
    blend[0x50] = 1;
    *(float *)(blend + 0x54) = .25f;
    *(int *)(blend + 0x68) = SH_MD6_END;
    *(int *)(sample_outputs + 0xb58) = 3000;
    *(int *)(sample_outputs + 0xb5c) = 16;
    CHECK(!fake_animation_sample(&g_ents[E_AI], NULL, 0));
    sample_fields[0x1a5] = 1;
    size_t size = fake_animation_sample(&g_ents[E_AI], NULL, 0);
    CHECK(size > sizeof(sh_animation_sample));
    sh_animation_sample *saved = malloc(size);
    CHECK(saved && !fake_animation_sample(&g_ents[E_AI], saved, size - 1));
    CHECK(saved && fake_animation_sample(&g_ents[E_AI], saved, size) == size);
    CHECK(saved && saved->completed_tick == -1);
    *(const void **)(sample_fields + 0x48) = sample_outputs;
    *(const void **)(sample_fields + 0x40) = NULL;
    sample_fields[0x1a5] = 0;
    sample_outputs[0xb54] = 1;
    *(int *)(sample_fields + 0x194) = 2;
    *(int *)(sample_fields + 0x198) = *(int *)(sample_fields + 0x19c) = 3;
    CHECK(fake_animation_sample(&g_ents[E_AI], NULL, 0) == size);
    sample_asset_live = 0;
    CHECK(!fake_animation_sample(&g_ents[E_AI], NULL, 0));
    sample_asset_live = 1;
    sh_script_engine test_engine = k_engine;
    test_engine.animation_sample = fake_animation_sample;
    sh_script_api_set_engine(&test_engine);
    run("api=1\non.spawn('ai/brute',function(self)\n"
        " local s=self:animation_snapshot(); local a,b,c=table.unpack(s.commands)\n"
        " assert(s.tick==3000 and s.completed_tick==3000 and s.delta_ticks==16 and #s.commands==3)\n"
        " assert(s.current_uses_completed and not s.history_uses_completed)\n"
        " assert(a.kind=='leaf' and a.clip=='elemental/bank' and a.frame==80.25 and a.frames==241 and a.fps==30)\n"
        " assert(b.clip=='elemental/turn' and b.weight==.25 and c.kind=='blend' and c.operation==1)\n"
        " after(.01,function() assert(self:animation_snapshot().tick==s.tick); print('held clock') end)\n"
        " after(.03,function() assert(self:animation_snapshot()==nil and s.commands[1].frame==80.25); "
        "print('retired source') end)\n print('sample delivered')\nend)\n");
    CHECK(has(log_now(), "sample delivered"));
    frame(16);
    CHECK(has(log_now(), "held clock"));
    g_ents[E_AI].alive = 0;
    frame(16);
    CHECK(has(log_now(), "retired source"));
    *(int *)(sample_outputs + 0xb58) = 3016;
    *(const char **)(left + 0x60) = second;
    CHECK(saved && saved->tick == 3000 && !strcmp((char *)saved + saved->commands[0].name, first));
    *(int *)right = SH_MD6_BLEND;
    CHECK(!fake_animation_sample(&g_ents[E_AI], NULL, 0));
    *(const void **)(sample_job + 0x18) = NULL;
    CHECK(!fake_animation_sample(&g_ents[E_AI], NULL, 0));
    free(saved);
    sh_script_api_set_engine(&k_engine);
}

static void test_shared_pose(void)
{
    sh_script_engine test_engine = k_engine;
    const char *source =
        "api = 1\n"
        "local rig=anim.pose_program(nil,{'body'},{1},{{1},{1}})\n"
        "on.spawn('ai/brute',function(self)\n"
        "  local denied,why=self:bind_pose(rig,{ent(1)})\n"
        "  print('foreign',denied,why)\n"
        "  local child=entity.spawn('props/crate',{7,8,9},90)\n"
        "  local ok,why=self:bind_pose(rig,{child})\n"
        "  print('bound',ok,why)\n"
        "  print('same',self:bind_pose(rig,{child}))\n"
        "end)\n";
    test_engine.joint_snapshot = f_joint_snapshot;
    sh_script_api_set_engine(&test_engine);
    run("api = 1\non.spawn('ai/brute',function(self)\n"
        " local a,t=self:joint_snapshot({'body'}); print('snapshot',t,#a,#a[1],a[1][2],a[1][4])\n"
        " print('missing',self:joint_snapshot({'body','missing'}))\n"
        " print('unpublished',self:joint_snapshot({'body','body'}))\n"
        "end)\n");
    CHECK(has(log_now(), "snapshot\t35\t1\t12\t-1.0\t3.0"));
    CHECK(has(log_now(), "missing\tnil\tthe model has no joint"));
    CHECK(has(log_now(), "unpublished\tnil\tthe entity has no published"));
    pose_sets=pose_clears=0;
    run(source);
    CHECK(has(log_now(),"bound\tnil\tsame-frame joint pose publication is unavailable"));
    CHECK(strstr(g_events,"getJointHandle")==NULL);
    frame(16);
    CHECK(!pose_sets && !pose_clears);
    test_engine.synchronous_joint_event_room=f_pose_room;
    sh_script_api_set_engine(&test_engine);
    pose_room=128;
    run("api = 1\n"
        "local n,i={},{}; for j=1,65 do n[j]='j'..j; i[j]=j end\n"
        "local dup=pcall(anim.pose_program,nil,n,{},{{1},{2,2}})\n"
        "local long={}; for j=1,257 do long[j]=1 end\n"
        "local wide=pcall(anim.pose_program,nil,n,{},{{1},long})\n"
        "local rig=anim.pose_program(nil,n,i,{i,i})\n"
        "on.spawn('ai/brute',function(self)\n"
        "  print('invalid roles',dup,wide)\n"
        "  print('large',self:bind_pose(rig,{entity.spawn('props/crate',{1,2,3})}))\n"
        "end)\n");
    CHECK(has(log_now(),"large\tnil\tpose model 2 needs 130 joint events per frame (engine limit 128)"));
    CHECK(has(log_now(),"invalid roles\tfalse\tfalse"));
    CHECK(strstr(g_events,"getJointHandle")==NULL);
    CHECK(!pose_sets && !pose_clears);
    pose_room=1;
    run(source);
    CHECK(has(log_now(),"bound\tnil\tthe model has too few free joint events"));
    CHECK(strstr(g_events,"getJointHandle")==NULL);
    pose_room=2;
    run(source);
    CHECK(has(log_now(),"foreign\tnil\tevery render entity must belong to this mod"));
    CHECK(has(log_now(),"bound\ttrue"));
    CHECK(has(log_now(),"same\ttrue"));
    frame(16);
    CHECK(pose_sets==2);
    CHECK(fabsf(pose_xyz[0]+4.f)<1e-4f && fabsf(pose_xyz[1]-4.f)<1e-4f && fabsf(pose_xyz[2]+4.f)<1e-4f);
    CHECK(fabsf(pose_angles[0])<1e-4f && fabsf(pose_angles[1])<1e-4f && fabsf(pose_angles[2])<1e-4f);
    sh_script_map_end();
    CHECK(pose_clears==2);
    frame(16);
    CHECK(pose_sets==2);
    run(source);
    g_ents[g_nents-1].alive=0;
    frame(16);
    frame(16);
    CHECK(pose_sets==2);
    run(source);
    pose_room=1;
    frame(16);
    CHECK(pose_sets==2 && pose_clears==2);
    pose_room=2;
    run(source);
    frame(16);
    CHECK(pose_sets==4);
    g_ents[E_AI].alive=0;
    frame(16);
    CHECK(pose_clears==4);
    frame(16);
    CHECK(pose_sets==4 && pose_clears==4);
    run(source);
    pose_sets=pose_clears=snapshot_calls=0;
    pose_tick=-1;
    frame(16);
    CHECK(snapshot_calls==1 && !pose_sets && !pose_clears);
    pose_tick=40;
    frame(16);
    CHECK(snapshot_calls==2 && pose_sets==2);
    yaw_axis(90,g_ents[E_AI].ax);
    g_ents[E_AI].pos[0]=2;
    g_ents[E_AI].pos[1]=3;
    frame(16);
    CHECK(snapshot_calls==3 && pose_sets==4);
    CHECK(fabsf(pose_xyz[0]+2.f)<1e-4f && fabsf(pose_xyz[1]-9.f)<1e-4f && fabsf(pose_xyz[2]+4.f)<1e-4f);
    CHECK(fabsf(pose_angles[1]-90.f)<1e-4f && !strstr(g_events,"getJointPos") && !strstr(g_events,"getJointAngle"));
    pose_tick=56;
    frame(16);
    CHECK(snapshot_calls==4 && pose_sets==6);
    pose_tick=-1;  /* The animator temporarily has no published sample. */
    frame(16);
    CHECK(snapshot_calls==5 && pose_sets==6 && pose_clears==0);
    pose_tick=72;
    frame(16);
    CHECK(snapshot_calls==6 && pose_sets==8);
    pose_tick=35;
    frame(16);
    frame(16);
    CHECK(snapshot_calls==7 && pose_sets==8 && pose_clears==2);
    pose_room=4;
    run("api = 1\nlocal p=anim.pose_program(nil,{'body','jaw'},{1,2},{{1,2},{1,2}})\n"
        "on.spawn('ai/brute',function(self) print('both',self:bind_pose(p,{entity.spawn('props/crate',{0,0,0})})) end)\n");
    CHECK(has(log_now(),"both\ttrue"));
    snapshot_calls=pose_sets=0;
    frame(16);
    CHECK(snapshot_calls==1 && pose_sets==4 && fabsf(pose_xyz[0]-8.f)<1e-4f);
    sh_script_map_end();
    /* Native pose_driver path lifts the 128-event limit cleanly (e.g. 137 joints > 64). */
    test_engine.synchronous_joint_event_room = NULL;
    test_engine.pose_bind = f_pose_bind;
    test_engine.pose_publish = f_pose_publish;
    test_engine.pose_unbind = f_pose_unbind;
    sh_script_api_set_engine(&test_engine);
    native_binds = native_publishes = native_unbinds = 0;
    memset(native_last_role_count, 0, sizeof native_last_role_count);
    pose_tick = 60;
    run("api = 1\n"
        "local n,i={},{}; for j=1,137 do n[j]='j'..j; i[j]=j end\n"
        "local rig=anim.pose_program(nil,n,i,{i,i})\n"
        "on.spawn('ai/brute',function(self)\n"
        "  print('native137',self:bind_pose(rig,{entity.spawn('props/crate',{1,2,3})}))\n"
        "end)\n");
    CHECK(has(log_now(), "native137\ttrue"));
    CHECK(native_binds == 1 && native_publishes >= 2 && native_last_role_count[1] == 137);
    pose_tick = 76;
    g_ents[E_AI].pos[0] += 500.f; /* teleport > 150 units re-anchors cleanly */
    frame(16);
    CHECK(native_last_role_count[1] == 137);
    sh_script_map_end();
    CHECK(native_unbinds == 1);
    sh_script_api_set_engine(&k_engine);
}

static void test_skel_joint_index(void)
{
    /* Layout matches idMD6Skel data: +2 uint16 count, +0xE uint16 table offset,
     * followed by count int16 global joint-pool handles. */
    uint8_t skel[64];
    int16_t *handles;
    memset(skel, 0, sizeof skel);
    *(uint16_t *)(skel + 2) = 4;
    *(uint16_t *)(skel + 0xE) = 16;
    handles = (int16_t *)(skel + 16);
    handles[0] = 0;
    handles[1] = 42;
    handles[2] = 0x0AD3; /* 2771: global handle, local index 2 */
    handles[3] = 512;
    CHECK(sh_script_skel_joint_index(skel, 0) == 0);
    CHECK(sh_script_skel_joint_index(skel, 42) == 1);
    CHECK(sh_script_skel_joint_index(skel, 0x0AD3) == 2);
    CHECK(sh_script_skel_joint_index(skel, 512) == 3);
    CHECK(sh_script_skel_joint_index(skel, 999) == -1);
    CHECK(sh_script_skel_joint_index(skel, -1) == -1);
    CHECK(sh_script_skel_joint_index(NULL, 0) == -1);
    *(uint16_t *)(skel + 2) = 0;
    CHECK(sh_script_skel_joint_index(skel, 0) == -1);
}

/* Fake idClip::ClipModelsTouchingBounds for K3 spatial query tests. */
typedef struct fake_cm {
    uint32_t spawn_id;
    uint32_t contents;
    float    mins[3];
    float    maxs[3];
} fake_cm;

static fake_cm g_fake_cms[16];
static int g_nfake_cms;
static uint32_t g_last_query_mask;

static int aabb_overlap(const float amin[3], const float amax[3], const float bmin[3], const float bmax[3])
{
    return amin[0] <= bmax[0] && amax[0] >= bmin[0] &&
           amin[1] <= bmax[1] && amax[1] >= bmin[1] &&
           amin[2] <= bmax[2] && amax[2] >= bmin[2];
}

static int f_touching_bounds(const float mins[3], const float maxs[3], uint32_t content_mask,
                             sh_script_bounds_hit *out, int max_hits)
{
    int i, n = 0;
    g_last_query_mask = content_mask;
    for (i = 0; i < g_nfake_cms && n < max_hits; i++) {
        if ((g_fake_cms[i].contents & content_mask) == 0) continue;
        if (!aabb_overlap(mins, maxs, g_fake_cms[i].mins, g_fake_cms[i].maxs)) continue;
        out[n].spawn_id = g_fake_cms[i].spawn_id;
        memcpy(out[n].mins, g_fake_cms[i].mins, 12);
        memcpy(out[n].maxs, g_fake_cms[i].maxs, 12);
        n++;
    }
    return n;
}

static void add_fake_cm(uint32_t sid, uint32_t contents, float x0, float y0, float z0, float x1, float y1, float z1)
{
    fake_cm *c = &g_fake_cms[g_nfake_cms++];
    c->spawn_id = sid;
    c->contents = contents;
    c->mins[0] = x0; c->mins[1] = y0; c->mins[2] = z0;
    c->maxs[0] = x1; c->maxs[1] = y1; c->maxs[2] = z1;
}

static void test_spatial_queries(void)
{
    sh_script_engine test_engine = k_engine;
    test_engine.touching_bounds = f_touching_bounds;
    sh_script_api_set_engine(&test_engine);

    /* Unavailable touching_bounds returns empty tables cleanly */
    sh_script_api_set_engine(&k_engine);
    run("api = 1\n"
        "on.map_start(function()\n"
        "  assert(#physics.overlap_box({0,0,0}, {100,100,100}) == 0)\n"
        "  assert(#physics.overlap_sphere({0,0,0}, 100) == 0)\n"
        "  assert(#physics.sweep_capsule({0,0,0}, {100,0,0}, 20) == 0)\n"
        "  print('unavail_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "unavail_ok"));

    sh_script_api_set_engine(&test_engine);
    g_nfake_cms = 0;
    g_last_query_mask = 0;

    /* Run script to set up the standard world entities first, then populate fake clip models for them. */
    run("api = 1\n"
        "on.map_start(function() print('ready') end)\n");
    /* E_AI owns TWO clip models (tests deduplication + min-distance/earliest-fraction selection):
     *   cm0: body [40, 10, -10]..[60, 30, 10]   (side hit at t=0.4, dist=10 from X-axis)
     *   cm1: arm  [30, 15, -10]..[45, 25, 10]   (side hit at t=0.3, dist=15 from X-axis)
     * E_STOCK_AI: [10, -5, -10]..[20, 5, 10]    (direct slab hit at t=0.1, dist=0)
     * E_PLAYER:   [115, -5, -10]..[125, 5, 10]  (end-cap hit at t=1.0, dist=15)
     * E_PROP:     [50, 25, -10]..[60, 35, 10]   (dist=25 from X-axis -> outside radius 20)
     * E_FAR:      [500, 0, 0]..[510, 10, 10]    (outside all local queries) */
    add_fake_cm(g_ents[E_AI].id,       0x0400u, 40,  10, -10,  60,  30, 10);
    add_fake_cm(g_ents[E_AI].id,       0x0400u, 30,  15, -10,  45,  25, 10);
    add_fake_cm(g_ents[E_STOCK_AI].id, 0x0400u, 10,  -5, -10,  20,   5, 10);
    add_fake_cm(g_ents[E_PLAYER].id,   0x8000u, 115, -5, -10, 125,   5, 10);
    add_fake_cm(g_ents[E_PROP].id,     0x2000u, 50,  25, -10,  60,  35, 10);
    add_fake_cm(g_ents[E_FAR].id,      0x0400u, 500,  0,   0, 510,  10, 10);

    run("api = 1\n"
        "on.map_start(function()\n"
        "  local ai0 = ent(0)\n"
        "  local ai1 = ent(1)\n"
        "  local ply = ent(2)\n"
        "  local prop = ent(3)\n"
        "  -- 1. overlap_box: deduplicates ai0's 2 clip models, respects ignore & content_mask & max_results\n"
        "  local box = physics.overlap_box({50, 10, 0}, {50, 30, 20})\n"
        "  assert(#box == 3, 'expected 3 distinct entities, got ' .. #box)\n"
        "  local seen_ai0 = 0\n"
        "  for i = 1, #box do if box[i] == ai0 then seen_ai0 = seen_ai0 + 1 end end\n"
        "  assert(seen_ai0 == 1, 'ai0 must be deduplicated')\n"
        "  local box_ign = physics.overlap_box({50, 10, 0}, {50, 30, 20}, { ignore = ai0 })\n"
        "  assert(#box_ign == 2)\n"
        "  local box_ign_list = physics.overlap_box({50, 10, 0}, {50, 30, 20}, { ignore = { ai0, prop } })\n"
        "  assert(#box_ign_list == 1 and box_ign_list[1] == ai1)\n"
        "  local box_mask = physics.overlap_box({50, 10, 0}, {50, 30, 20}, { content_mask = 0x0400 })\n"
        "  assert(#box_mask == 2)\n"
        "  local box_cap = physics.overlap_box({50, 10, 0}, {50, 30, 20}, { max_results = 1 })\n"
        "  assert(#box_cap == 1)\n"
        "  local box_empty = physics.overlap_box({-500, -500, 0}, {10, 10, 10})\n"
        "  assert(#box_empty == 0)\n"
        "  -- 2. overlap_sphere: exact AABB-to-sphere radius filtering + nearest-first order\n"
        "  -- Center (0,0,0), radius 45:\n"
        "  --   ai1 AABB [10,-5,-10]..[20,5,10] -> closest (10,0,0), dist = 10\n"
        "  --   ai0 cm1 [30,15,-10]..[45,25,10] -> closest (30,15,0), dist = sqrt(1125) ~= 33.54\n"
        "  --   ai0 cm0 [40,10,-10]..[60,30,10] -> closest (40,10,0), dist = sqrt(1700) ~= 41.23\n"
        "  --   prop    [50,25,-10]..[60,35,10] -> closest (50,25,0), dist = sqrt(3125) ~= 55.90 (outside 45!)\n"
        "  local sph = physics.overlap_sphere({0, 0, 0}, 45)\n"
        "  assert(#sph == 2, 'sphere expected 2, got ' .. #sph)\n"
        "  assert(sph[1] == ai1 and sph[2] == ai0, 'sphere must be nearest-first')\n"
        "  -- Sphere radius 35 includes ai1 (10) and ai0 via cm1 (33.54), excludes prop (55.90)\n"
        "  local sph_tight = physics.overlap_sphere({0, 0, 0}, 35)\n"
        "  assert(#sph_tight == 2 and sph_tight[1] == ai1 and sph_tight[2] == ai0)\n"
        "  -- 3. sweep_capsule: segment (0,0,0)->(100,0,0) radius 20\n"
        "  --   ai1: slab hit at t=0.10, dist=0\n"
        "  --   ai0: cm1 hit at t=0.30 (dist=15), cm0 hit at t=0.40 (dist=10) -> earliest fraction 0.30 wins!\n"
        "  --   ply: end-cap hit at t=1.00, dist=15\n"
        "  --   prop: dist=25 > 20 -> filtered out!\n"
        "  local sw = physics.sweep_capsule({0, 0, 0}, {100, 0, 0}, 20)\n"
        "  assert(#sw == 3, 'sweep expected 3 hits, got ' .. #sw)\n"
        "  assert(sw[1].entity == ai1 and math.abs(sw[1].fraction - 0.1) < 1e-4 and sw[1].distance < 1e-4)\n"
        "  assert(sw[2].entity == ai0 and math.abs(sw[2].fraction - 0.3) < 1e-4 and math.abs(sw[2].distance - 15) < 1e-3)\n"
        "  assert(sw[3].entity == ply and math.abs(sw[3].fraction - 1.0) < 1e-4 and math.abs(sw[3].distance - 15) < 1e-3)\n"
        "  assert(math.abs(sw[3].point.x - 115) < 1e-3 and math.abs(sw[3].point.y) < 1e-3)\n"
        "  local sw_ign = physics.sweep_capsule({0, 0, 0}, {100, 0, 0}, 20, { ignore = { ai1, ply } })\n"
        "  assert(#sw_ign == 1 and sw_ign[1].entity == ai0)\n"
        "  print('spatial_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "spatial_ok"));
    CHECK(g_last_query_mask == 0xFFFFFFFFu);

    /* Refusals */
    run("api = 1\n"
        "on.map_start(function()\n"
        "  assert(not pcall(physics.overlap_box, {0,0,0}, {-1, 1, 1}))\n"
        "  assert(not pcall(physics.overlap_sphere, {0,0,0}, -5))\n"
        "  assert(not pcall(physics.sweep_capsule, {0,0,0}, {10,0,0}, -1))\n"
        "  assert(not pcall(physics.overlap_box, {0,0,0}, {1,1,1}, 'bad'))\n"
        "  assert(not pcall(physics.overlap_box, {0,0,0}, {1,1,1}, { max_results = 0 }))\n"
        "  print('spatial_refusals_ok')\n"
        "end)\n");
    CHECK(has(log_now(), "spatial_refusals_ok"));

    sh_script_api_set_engine(&k_engine);
}

static void test_client_pose_on_replicated_mod_entity(void)
{
    sh_script_engine test_engine = k_engine;
    test_engine.synchronous_joint_event_room = f_pose_room;
    pose_room = 128;
    pose_clears = 0;
    test_engine.joint_snapshot = f_joint_snapshot;
    test_engine.pose_bind = f_pose_bind;
    test_engine.pose_publish = f_pose_publish;
    test_engine.pose_unbind = f_pose_unbind;
    sh_script_api_set_engine(&test_engine);
    native_binds = native_publishes = native_unbinds = 0;
    memset(native_last_role_count, 0, sizeof native_last_role_count);
    pose_tick = 88;

    sh_script_set_realm(SH_API_REALM_CLIENT);
    /* ent(3) is mods/apitest1/props/crate replicated from Host (owner_mod == -1, not locally spawned);
     * ent(1) is stock ai/demon/imp and must still be refused as foreign. */
    run("api = 1\n"
        "on.spawn('ai/brute', function() error('server spawn hook must not run on client') end)\n"
        "local rig = anim.pose_program(nil, {'body'}, {1}, {{1}, {1}})\n"
        "on.map_start(function()\n"
        "  local host_ent = ent(0)\n"
        "  local stock_ent = ent(1)\n"
        "  local repl_mod_ent = ent(3)\n"
        "  local denied, why = host_ent:bind_pose(rig, { stock_ent })\n"
        "  print('cli_foreign', denied, why)\n"
        "  local ok, bwhy = host_ent:bind_pose(rig, { repl_mod_ent })\n"
        "  print('cli_bound', ok, bwhy)\n"
        "  host_ent:unbind_pose()\n"
        "  print('cli_unbound')\n"
        "end)\n");
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
    CHECK(has(log_now(), "cli_foreign\tnil\tevery render entity must belong to this mod"));
    CHECK(has(g_log, "cli_bound\ttrue"));
    CHECK(has(g_log, "cli_unbound"));
    CHECK(native_binds == 1 && native_publishes >= 2 && native_unbinds == 1);
    CHECK(pose_clears == 0); /* Native role teardown owns no script joint events. */

    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    sh_script_api_set_engine(&k_engine);
}

int main(void)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(&k_engine);
    sh_script_ai_set_engine(&k_ai_engine);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_player_register();
    sh_script_api_register();   /* idempotent */
    sh_script_handles_set_resolver(h_resolve);

    sh_script_api_frame();
    CHECK(g_slot_scans == 0);
    CHECK(sh_script_api_has_room() && sh_script_api_has_room() && g_slot_scans == 1);
    sh_script_api_frame();
    CHECK(g_slot_scans == 1);
    CHECK(sh_script_api_has_room() && g_slot_scans == 2);

    test_reads();
    test_writes();
    test_face_body();
    test_any_entity();
    test_refusals();
    test_spawn();
    test_world();
    test_spatial_queries();
    test_ground_and_difficulty();
    test_trace_as_demon();
    test_animation();
    test_view_angle();
    test_shared_pose();
    test_skel_joint_index();
    test_animation_sample();
    test_tint();
    test_client_pose_on_replicated_mod_entity();
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
    printf(g_fail ? "script_api_test: FAILED\n" : "script_api_test: ok\n");
    return g_fail;
}
