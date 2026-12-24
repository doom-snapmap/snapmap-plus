/* script_api_ai_test.c -- the AI calls of mod scripts (src/backend/script/api/ai/script_api_ai.c), with no engine: the runtime
 * runs real scripts over a fake engine that records every event sent. Covers the event catalogue against the build
 * 13954591 registry (tests/fixtures/scripts/event_registry_13954591.txt, given on the command line), what each call
 * sends and each query answers, the engine's fire control calls, the Tyrant's brain calls, and every refusal sentence. */
#include "heap_out.h"
#include "script/api/ai/script_flight_line.h"
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_hooks.h"
#include "script/api/ai/script_api_ai.h"
#include "script/script_api_common.h"
#include "../src/third_party/lua/lauxlib.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

/* ------------------------------------------------------------ the source */

typedef struct { char salt[16]; char path[64]; char *text; } tfile;
static tfile g_files[16];
static int g_nfiles;

static void files_clear(void)
{
    int i;
    for (i = 0; i < g_nfiles; i++) free(g_files[i].text);
    g_nfiles = 0;
}

static void file_add(const char *salt, const char *path, const char *text)
{
    tfile *f = &g_files[g_nfiles++];
    strcpy(f->salt, salt);
    strcpy(f->path, path);
    f->text = _strdup(text);
}

static int src_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fnctx)
{
    int i, n = 0;
    (void)ctx;
    for (i = 0; i < g_nfiles; i++) if (!strcmp(g_files[i].salt, salt)) { fn(fnctx, g_files[i].path); n++; }
    return n;
}

static int src_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    int i;
    (void)ctx;
    for (i = 0; i < g_nfiles; i++)
        if (!strcmp(g_files[i].salt, salt) && !_stricmp(g_files[i].path, rel)) {
            *text = _strdup(g_files[i].text);
            *len = strlen(*text);
            return 1;
        }
    return 0;
}

static void src_release(void *ctx, char *text) { (void)ctx; free(text); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_release };

/* ------------------------------------------------------- the fake engine */

typedef struct fent {
    int   live, is_ai;
    float origin[3], yaw;
    int   enemy;           /* spawn id of the enemy, 0 none */
    int   awareness;
    int   move_status, flies, flight_enabled, flight_traversal;
    int   action_entity, refuse_entity_move;
    int   trigger;
    int   visible;         /* isEntityVisible answer */
    int   parked;
    int   path_calls;      /* path() calls so far; searching until path_ready of them */
    int   path_ready;
    int   path_none;       /* answer "no path" */
    int   path_long;       /* path_points answers this many points (0: three) */
    /* the calls the brain needs */
    float recoil;
    char  weapon_use[64];  /* the weapon-use entry selected */
    char  anim_var[32];    /* the anim web variable last set (ai:anim_variable) and its value */
    float anim_val;
    int   ready;           /* weapon_ready answer (-1 no weapon) */
    float aim[3];
    int   aimed;
    char  pain[512];
    int   block_reaction, block_ms;
    int   pain_asked, pain_joint, falter_joint; float pain_damage;
    uint32_t monster;      /* getMonsterType */
    char  node[96];        /* the animWeb node playing */
    float vel[3];
    /* the weapon: the hand the behaviour fires from (0: the engine's default,
     * the right hand), the inventory and the hand each read asked */
    int   weapon_hand;
    int   nitems;
    const char *item[4];
    int   item_hand[4];
    int   asked_hand;
    const char *held;      /* the item the engine holds in the hand (ai:held) */
    /* the engine's fire control and aim focus (the fire calls) */
    int   sim;             /* the events change this state as the engine would */
    int   fire_state, fire_anim;
    int   focus_valid;
    float focus_point[3], focus_radius;
    int   precision, require, tracking, body_rot;
    int   muzzle;          /* the engine's muzzle test answer (-1: unavailable) */
    int   muzzle_mode, muzzle_hand;
    int   gate;            /* the fire gate passes for a checked pull */
    int   clear_moves;
    unsigned no_turn_entry; /* bit per idle turn type: no turnParms entry */
    /* a step of the engine's: the animFSM's stage and the command it waits on */
    int   moving, stage, waiting, idle_turn_on, idle_turn;
    float idle_seconds;
    int   interrupts;
    unsigned char conductor_storage[0x23d70]; /* space for the real actor offsets */
} fent;

/* The world: a wall across x = g_wall_x (0: none) up to g_wall_top, and no
 * ground past x = g_hole_x (0: ground everywhere at z 0). */
static float g_wall_x, g_wall_top = 1000.0f, g_hole_x;
/* A player or a demon standing across x = g_actor_x (0: none): the plain
 * sight stops at it, a navigation trace (world_clear, world_ground) does not. */
static float g_actor_x;

#define NENT 16
static fent g_ent[NENT];
static uint32_t g_frame;
static char g_events[16384];

static void *fake_resolve(uint32_t id) { return id < NENT && g_ent[id].live ? &g_ent[id] : NULL; }
static int idx_of(void *e) { return (int)((fent *)e - g_ent); }

static void *f_entity(sh_script_handle h) { return sh_script_handle_entity(h); }
static sh_script_handle f_handle_of(void *e)
{
    uint32_t id = (uint32_t)idx_of(e);
    sh_script_handle h = sh_script_handles_find(id, NULL);
    return h ? h : sh_script_handles_ref(id);
}
static int f_is_ai(void *e) { return ((fent *)e)->is_ai; }
static int f_origin(void *e, float out[3]) { memcpy(out, ((fent *)e)->origin, 12); return 1; }
static int f_yaw(void *e, float *d) { *d = ((fent *)e)->yaw; return 1; }

static int f_replace_action_entity(void *ai, void *expected, void *next)
{
    fent *f = ai;
    if (fake_resolve(f->action_entity) != expected) return 0;
    f->action_entity = next ? idx_of(next) : 0;
    return 1;
}

static void ev_cat(const char *s)
{
    if (strlen(g_events) + strlen(s) + 2 < sizeof g_events) strcat(g_events, s);
}

/* The temp memory of every fake demon: the order SnapMap's Follow left (tempMemory_Remove takes it, f_event). */
static sh_ai_order g_order;
static int g_native_body_busy, g_no_path_state, g_release_refused, g_order_reads, g_script_ready;

static int f_event(void *e, int ev, const sh_ai_arg *args, int n, double *ret)
{
    if (ev == SH_AI_EV_MOVE_TO_ENTITY) {
        fent *f = e;
        CHECK(fake_resolve(f->action_entity) != NULL);  /* ActionEntityDeleted runs independently of the route. */
        if (f->refuse_entity_move) return 0;
    }
    if (ev == SH_AI_EV_GET_MONSTER_TYPE) { if (ret) *ret = ((fent *)e)->monster; return 1; }
    if (ev == SH_AI_EV_TEMP_MEMORY_REMOVE && n == 1 && g_order.kind &&
        !strcmp(args[0].s, SH_AI_ORDER_KEYS[g_order.kind]))
        g_order.kind = SH_AI_ORDER_NONE;
    char line[256];
    int i;
    CHECK(sh_ai_args_fit(SH_AI_EVENTS[ev].format, args, n));
    snprintf(line, sizeof line, "%d:%s(", idx_of(e), SH_AI_EVENTS[ev].name);
    ev_cat(line);
    for (i = 0; i < n; i++) {
        const sh_ai_arg *a = &args[i];
        switch (a->type) {
        case 'v': snprintf(line, sizeof line, "%g %g %g", a->v[0], a->v[1], a->v[2]); break;
        case 'i': case 'b': snprintf(line, sizeof line, "%d", a->i); break;
        case 'f': snprintf(line, sizeof line, "%g", a->f); break;
        case 's': case '1': ev_cat(i ? "," : ""); ev_cat(a->s); continue;
        case 'e': snprintf(line, sizeof line, "e%d", idx_of(a->ent)); break;
        case '4': snprintf(line, sizeof line, "noanim"); break;
        default: snprintf(line, sizeof line, "?");
        }
        ev_cat(i ? "," : "");
        ev_cat(line);
    }
    ev_cat(")\n");
    if (((fent *)e)->sim) {
        fent *f = (fent *)e;
        switch (ev) {
        case SH_AI_EV_SET_FIRE_MODE: f->fire_state = args[0].i; break;
        case SH_AI_EV_PULL_TRIGGER: case SH_AI_EV_PULL_TRIGGER_LEFT: f->trigger = 1; break;
        case SH_AI_EV_RELEASE_TRIGGER: case SH_AI_EV_RELEASE_TRIGGER_LEFT: f->trigger = 0; break;
        case SH_AI_EV_AE_PULL_TRIGGER: f->trigger = args[2].i ? f->gate : 1; break;
        case SH_AI_EV_ENABLE_HEAD_TRACKING: f->tracking = args[0].i; break;
        case SH_AI_EV_ENABLE_BODY_ROTATION: f->body_rot = args[0].i; break;
        case SH_AI_EV_CLEAR_AIM_FOCUS: f->focus_valid = 0; break;
        case SH_AI_EV_SET_FOCUS: f->focus_valid = 1; break;
        default: break;
        }
    }
    if (ret) {
        if (ev == SH_AI_EV_IS_ENTITY_VISIBLE) *ret = ((fent *)e)->visible;
        else if (ev == SH_AI_EV_HAS_AWARENESS_OF_ENEMY) *ret = ((fent *)e)->enemy != 0;
        else *ret = 0;
    }
    return 1;
}

static int f_park(void *e, int scripted_combat)
{
    if (scripted_combat) ev_cat("scripted combat park\n");
    if (!((fent *)e)->parked) ev_cat("park\n");
    ((fent *)e)->parked = 1;
    return 1;
}
static int f_release(void *e, int scripted_combat)
{
    if (g_release_refused) return -1;
    if (scripted_combat) ev_cat("scripted combat\n");
    ev_cat("release\n");
    ((fent *)e)->parked = 0;
    return 1;
}
static int f_anim_variable(void *ai, const char *name, float value)
{
    if (strcmp(name, "hangoutIndex") && strcmp(name, "painIndex")) return 0;   /* the web's variables */
    snprintf(((fent *)ai)->anim_var, sizeof ((fent *)ai)->anim_var, "%s", name);
    ((fent *)ai)->anim_val = value;
    return 1;
}
/* The relation rows the fake senses hold for every demon: entity 2 hated (and out of range-limit), entity 3
 * neutral, entity 4 removed (left out), entity 5 a row with an emotion no name has (left out by the call). */
static int g_rel_unreadable;
static int f_relations(void *ai, sh_ai_relation *out, int cap)
{
    static const struct { int id, respect, emotion, unlimited; } rows[] = {
        { 2, 2, 6, 1 }, { 3, 3, 10, 0 }, { 4, 2, 5, 0 }, { 5, 2, 99, 0 },
    };
    int i, n = 0;
    (void)ai;
    if (g_rel_unreadable) return -1;
    for (i = 0; i < (int)(sizeof rows / sizeof rows[0]) && n < cap; i++) {
        if (!g_ent[rows[i].id].live) continue;
        out[n].entity = &g_ent[rows[i].id];
        out[n].respect = rows[i].respect;
        out[n].emotion = rows[i].emotion;
        out[n].unlimited = rows[i].unlimited;
        out[n].player_life = i == 0 ? 3 : 0;
        n++;
    }
    return n;
}
/* entity 2 (the player) is off-limits; a non-AI is no actor */
static int f_off_limits(void *e) { fent *x = (fent *)e; return x == &g_ent[2] ? 1 : x->is_ai ? 0 : -1; }
static void *f_enemy(void *e) { int id = ((fent *)e)->enemy; return id ? &g_ent[id] : NULL; }
static int f_awareness(void *ai, void *t) { (void)t; return ((fent *)ai)->awareness; }
static int f_move_status(void *e) { return ((fent *)e)->move_status; }
static int f_trigger(void *e, int hand) { ((fent *)e)->asked_hand = hand; return ((fent *)e)->trigger; }
static struct { int key, pending; uint32_t frame; float goal[3]; } path_jobs[16];
static int path_job_count, path_polls, consuming_paths;

/* DOOM returns a completed request once. A second native read starts a new one. */
static int f_query_status(fent *f, int key, const float goal[3], float answer[3])
{
    memcpy(answer, goal, sizeof path_jobs[0].goal);
    if (!consuming_paths) {
        if (f->path_none) return 2;
        return ++f->path_calls <= f->path_ready ? 1 : 0;
    }
    int i;
    path_polls++;
    for (i = 0; i < path_job_count && path_jobs[i].key != key; i++) {}
    if (i == path_job_count) {
        if (i >= (int)_countof(path_jobs)) return -1;
        path_jobs[path_job_count++].key = key;
    }
    if (!path_jobs[i].pending || path_jobs[i].frame == g_frame) {
        path_jobs[i].pending = 1;
        path_jobs[i].frame = g_frame;
        memcpy(path_jobs[i].goal, goal, sizeof path_jobs[i].goal);
        return 1;
    }
    path_jobs[i].pending = 0;
    memcpy(answer, path_jobs[i].goal, sizeof path_jobs[i].goal);
    return f->path_none ? 2 : 0;
}

static int f_path(void *ai, const float goal[3], int key, float *len)
{
    fent *f = (fent *)ai;
    float answer[3];
    int status = f_query_status(f, key, goal, answer);
    if (status) return status;
    *len = (float)(fabs(answer[0] - f->origin[0]) + fabs(answer[1] - f->origin[1]));
    return 0;
}
static uint32_t f_frame(void) { return g_frame; }

static int f_eye(void *ai, float out[3]) { memcpy(out, ((fent *)ai)->origin, 12); out[2] += 80; return 1; }
static int f_sight(void *ai, const float a[3], const float b[3], void *target)
{
    (void)ai; (void)target;
    if (g_actor_x != 0 && (a[0] - g_actor_x) * (b[0] - g_actor_x) < 0) return 0;
    if (g_wall_x != 0 && (a[0] - g_wall_x) * (b[0] - g_wall_x) < 0) {
        float t = (g_wall_x - a[0]) / (b[0] - a[0]);
        if (a[2] + (b[2] - a[2]) * t < g_wall_top) return 0;
    }
    return 1;
}
static int f_ground(const float pos[3], float out[3])
{
    if (g_hole_x != 0 && pos[0] > g_hole_x) return 0;
    out[0] = pos[0]; out[1] = pos[1]; out[2] = 0;
    return 1;
}
/* the world alone: the wall, never an actor */
static int f_world_clear(void *ai, const float a[3], const float b[3])
{
    float actor = g_actor_x;
    int r;
    g_actor_x = 0;
    r = f_sight(ai, a, b, NULL);
    g_actor_x = actor;
    return r;
}
static int f_world_ground(void *ai, const float pos[3], float out[3]) { (void)ai; return f_ground(pos, out); }
/* node "evade/side": two clips, 200 inches left and right; "evade/still": no clip; "melee/swipe": one clip with
 * no root motion (an attack that swipes in place); "melee/lunge": one clip 300 inches forward */
static int f_anim_delta(void *ai, const char *node, int index, float out[3], int *count)
{
    (void)ai;
    if (!_stricmp(node, "evade/side")) {
        *count = 2;
        if (index < 0 || index > 1) return 0;
        out[0] = 0; out[1] = index ? -200.0f : 200.0f; out[2] = 0;
        return 1;
    }
    if (!_stricmp(node, "evade/still")) { *count = 0; return 0; }
    if (!_stricmp(node, "melee/swipe") || !_stricmp(node, "melee/lunge")) {
        *count = 1;
        if (index != 0) return 0;
        out[0] = _stricmp(node, "melee/lunge") ? 0.0f : 300.0f; out[1] = 0; out[2] = 0;
        return 1;
    }
    *count = 0;
    return -1;
}
static int f_set_recoil(void *ai, float a) { ((fent *)ai)->recoil = a; return 1; }
static int f_weapon_use(void *ai, const char *name)
{
    if (strcmp(name, "default") && strcmp(name, "recoil:")) return 0;
    snprintf(((fent *)ai)->weapon_use, sizeof ((fent *)ai)->weapon_use, "%s", name);
    return 1;
}
static int f_weapon_ready(void *ai, int hand) { ((fent *)ai)->asked_hand = hand; return ((fent *)ai)->ready; }
static int f_weapon_hand(void *ai) { return ((fent *)ai)->weapon_hand ? ((fent *)ai)->weapon_hand : SH_AI_HAND_RIGHT; }
static int f_item(void *ai, int index, char *decl, size_t cap, int *hand)
{
    fent *e = (fent *)ai;
    if (index >= e->nitems) return 0;
    strcpy_s(decl, cap, e->item[index]);
    *hand = e->item_hand[index];
    return 1;
}
static int f_aim_point(void *ai, const float p[3]) { memcpy(((fent *)ai)->aim, p, 12); ((fent *)ai)->aimed = 1; return 1; }
static int f_fire_modes(void *ai, int *state, int *anim)
{
    *state = ((fent *)ai)->fire_state; *anim = ((fent *)ai)->fire_anim;
    return 1;
}
static int f_focus_state(void *ai, sh_ai_focus_state *out)
{
    fent *f = (fent *)ai;
    out->valid = f->focus_valid;
    memcpy(out->point, f->focus_point, 12);
    out->radius = f->focus_radius;
    out->precision = f->precision;
    out->require_muzzle = f->require;
    out->tracking = f->tracking;
    out->body_rotation = f->body_rot;
    return 1;
}
static int f_muzzle_test(void *ai, int hand, int mode)
{
    fent *f = (fent *)ai;
    f->muzzle_hand = hand; f->muzzle_mode = mode;
    return f->muzzle;
}
static int f_clear_move(void *ai) { ((fent *)ai)->clear_moves++; ev_cat("clear_move\n"); return 1; }
static int f_reset_motion_correction(void *ai) { ev_cat("reset_correction\n"); return ai == &g_ent[1]; }
static int ground_state;
static int f_on_ground(void *ai) { return ai == &g_ent[1] ? ground_state : -1; }
static int f_idle_turn_entry(void *ai, int turn) { return !(((fent *)ai)->no_turn_entry & (1u << turn)); }
/* the laser targeter and the rear footsteps: the engine side is asked with the tag and the whole decl names */
static int g_no_targeter, g_no_ribbon, g_no_table;
static int f_laser_add(void *ai, const char *tag, const char *ribbon)
{
    char line[256];
    (void)ai;
    if (g_no_targeter) return 0;
    if (ribbon && g_no_ribbon) return -2;
    snprintf(line, sizeof line, "laser_add %s %s\n", tag, ribbon ? ribbon : "(decl)");
    ev_cat(line);
    return 1;
}
static int f_laser_remove(void *ai, const char *tag)
{
    char line[160];
    (void)ai;
    if (g_no_targeter) return 0;
    snprintf(line, sizeof line, "laser_remove %s\n", tag);
    ev_cat(line);
    return 1;
}
static int f_rear_footsteps(void *ai, const char *front, const char *rear)
{
    char line[400];
    (void)ai;
    if (g_no_table) return -2;
    snprintf(line, sizeof line, "rear_footsteps %s -> %s\n", front, rear);
    ev_cat(line);
    return 1;
}
static int g_no_wound, g_no_mesh, g_no_rig;
static int f_posed_legs(void *ai)
{
    (void)ai;
    if (g_no_rig) return 0;
    ev_cat("posed_legs\n");
    return 1;
}
static int f_fk_reference_pose(void *ai)
{
    (void)ai;
    ev_cat("fk_reference_pose\n");
    return 1;
}
static int g_wound_counts_ready = 1;
static int f_wound_damage_counts(void *ai, int on)
{
    (void)ai;
    ev_cat(on ? "wound_damage_counts on\n" : "wound_damage_counts off\n");
    return g_wound_counts_ready;
}
static int g_destructible_ready = 1;
static int f_destructible(void)
{
    ev_cat("destructible\n");
    return g_destructible_ready ? 1 : -1;
}
static int f_interrupt_blend(void *ai, int mode)
{
    char line[48];
    snprintf(line, sizeof line, "%d:interrupt_blend(%d)\n", idx_of(ai), mode);
    ev_cat(line);
    return 1;
}
static int f_held(void *ai, int hand, char *decl, size_t cap)
{
    fent *e = (fent *)ai;
    (void)hand;
    if (!e->held) return 0;
    strncpy_s(decl, cap, e->held, _TRUNCATE);
    return 1;
}

static int f_wound_hides(void *ai, const char *wound, const char *const *meshes, int n)
{
    char line[600];
    int i, used;
    (void)ai;
    if (g_no_wound) return -2;
    if (g_no_mesh) return -3;
    used = snprintf(line, sizeof line, "wound_hides %s:", wound);
    for (i = 0; i < n && used > 0 && used < (int)sizeof line; i++)
        used += snprintf(line + used, sizeof line - (size_t)used, " %s", meshes[i]);
    if (used > 0 && used < (int)sizeof line - 1) { line[used] = '\n'; line[used + 1] = 0; }
    ev_cat(line);
    return 1;
}
static int f_wound_effect(void *ent, const char *wound, const char *condition)
{
    char line[240];
    snprintf(line, sizeof line, "wound_effect %d %s %s\n", idx_of(ent), wound, condition);
    ev_cat(line);
    return !strcmp(condition, "FX_UNKNOWN") ? -3 : 1;
}

static int f_wound_disables_hit_group(void *ent, const char *wound, const char *group)
{
    char line[240];
    snprintf(line, sizeof line, "disable_hit_group %d %s %s\n", idx_of(ent), wound, group);
    ev_cat(line);
    return strstr(wound, "/missing") ? -2 : 1;
}

static const sh_script_ai_engine g_fake;
static int f_anim_valid(void *ai, const char *node, unsigned tests, int side, unsigned seed, int *index)
{
    return sh_ai_anim_valid_run(&g_fake, ai, node, tests, side, seed, 100, index);
}
static int f_path_points(void *ai, const float goal[3], int key, float (**outp)[3], int *n, float *length)
{
    fent *f = (fent *)ai;
    float (*out)[3];
    int k, count = f->path_long ? f->path_long : 3;
    *outp = NULL;
    float answer[3];
    int status = f_query_status(f, key, goal, answer);
    if (status) return status;
    goal = answer;
    *length = (float)(fabs(goal[0] - f->origin[0]) + fabs(goal[1] - f->origin[1]));
    out = (float (*)[3])malloc((size_t)count * sizeof *out);   /* as the engine side: the whole path, malloc'd */
    if (!out) return -1;
    if (f->path_long) {
        for (k = 0; k < count; k++) { out[k][0] = (float)k; out[k][1] = 0; out[k][2] = 0; }
    } else {
        memcpy(out[0], f->origin, 12);
        out[1][0] = goal[0]; out[1][1] = f->origin[1]; out[1][2] = 0;
        memcpy(out[2], goal, 12);
    }
    *outp = out;
    *n = count;
    return 0;
}
static int f_firing(void *ai, const sh_ai_position_query *q, float out[3]) { return sh_ai_firing_run(&g_fake, ai, q, 200, out); }
static int f_spline(void *ai, const sh_ai_spline_query *q, float (*out)[3], int cap, int *n)
{
    return sh_ai_spline_run(&g_fake, ai, q, out, cap, n);
}
static int f_pain_string(void *ai, const char *t) { strcpy(((fent *)ai)->pain, t ? t : "(engine)"); return 1; }
static int f_block_pain(void *ai, int r, int ms) { ((fent *)ai)->block_reaction = r; ((fent *)ai)->block_ms = ms; return 1; }
static int f_request_pain(void *ai, int r, float damage, int joint, char *why, size_t cap)
{
    ((fent *)ai)->pain_joint = joint;
    if (r == 6) ((fent *)ai)->falter_joint = joint;
    ((fent *)ai)->pain_asked = r; ((fent *)ai)->pain_damage = damage;
    if (r == 3) { strncpy(why, "the pain graph has no clip for it", cap - 1); why[cap - 1] = '\0'; return 0; }
    return 1;
}

static int f_step_state(void *ai, sh_ai_step_state *out)
{
    fent *f = (fent *)ai;
    out->moving = f->moving; out->stage = f->stage; out->waiting = f->waiting;
    out->idle_turn = f->idle_turn_on ? f->idle_turn : -1;
    out->idle_seconds = f->idle_seconds;
    return 1;
}
static int f_step_interrupt(void *ai)
{
    fent *f = (fent *)ai;
    int was = f->waiting;
    f->interrupts++; f->waiting = 0;
    ev_cat("step_interrupt\n");
    return was;
}

static int g_gore_calls;
static int f_gore_init(void *ai)
{
    (void)ai;
    g_gore_calls++;
    return 1;
}

static int f_snapmap_order(void *ai, sh_ai_order *out)
{
    (void)ai;
    g_order_reads++;
    if (g_order.kind == SH_AI_ORDER_NONE) return 0;
    *out = g_order;
    return 1;
}

static int g_reacting;
static int f_body_status(void *ai, enum sh_ai_body_query query)
{
    (void)ai;
    if (query == SH_AI_BODY_REACTING) return g_reacting;
    if (query == SH_AI_BODY_SCRIPT_READY) return g_script_ready;
    return query == SH_AI_BODY_PATH && g_no_path_state ? -1 : g_native_body_busy;
}

static int f_flies(void *ai) { return ((fent *)ai)->flies; }
static int f_flight_enabled(void *ai, int set)
{
    fent *e = ai;
    if (!e->flies) return -1;
    if (set >= 0) e->flight_enabled = set;
    return e->flight_enabled;
}
static int f_flight_traversal(void *ai) { return ((fent *)ai)->flies ? ((fent *)ai)->flight_traversal : -1; }
static int f_flight_traversals_ahead(void *ai) { return ((fent *)ai)->flies ? 0 : -1; }
static int f_charge_destination(void *ai, float out[3])
{
    if (!((fent *)ai)->flies) return 0;
    out[0] = 11; out[1] = 12; out[2] = 13;
    return 1;
}
static int f_level_flight(void *ai) { return ((fent *)ai)->flies; }
static int f_flight_bank(void *ai, float *bank)
{
    if (!((fent *)ai)->flies) return 0;
    *bank = -0.5f;
    return 1;
}
static int f_configure_charge(void *ai, const float v[8])
{
    return ((fent *)ai)->flies && v[0] == 1800 && v[1] == 2000 && v[2] == 50 && v[3] == 100 &&
           v[4] == .8f && v[5] == .05f && v[6] == .1f && v[7] == 5;
}
static int f_detonate(void *ai) { return ((fent *)ai)->flies; }
static int f_flight_anim_line(void *ai, const float from[3], const float delta[3])
{
    return ((fent *)ai)->flies && from[2] == 300 && delta[1] > 0;
}
static int f_flight_area(void *ai, const float pos[3], float out[3])
{
    if (!((fent *)ai)->flies) return 0;
    memcpy(out, pos, 3 * sizeof *pos);
    if (out[0] > 10) out[0] = 10;
    return 1;
}

static int f_clear_enemy(void *ai) { (void)ai; ev_cat("clear_enemy\n"); return 1; }

static const sh_script_ai_engine g_fake = {
    f_entity, f_handle_of, f_is_ai, f_origin, f_yaw, f_event, f_park, f_enemy, f_awareness,
    f_move_status, f_trigger, f_path, f_frame,
    f_eye, f_sight, f_ground, f_anim_delta,
    f_set_recoil, f_weapon_ready, f_aim_point, f_anim_valid, f_path_points, f_firing, f_spline,
    f_pain_string, f_block_pain, f_weapon_hand, f_item,
    f_fire_modes, f_focus_state, f_muzzle_test, f_clear_move, f_idle_turn_entry,
    f_laser_add, f_laser_remove, f_rear_footsteps,
    f_step_state, f_step_interrupt, f_gore_init, f_wound_hides, f_held, f_posed_legs, f_fk_reference_pose,
    f_interrupt_blend, f_destructible, f_weapon_use, f_wound_damage_counts, f_snapmap_order,
    f_release, f_anim_variable, f_relations, f_off_limits, f_world_clear, f_world_ground, f_request_pain, f_wound_effect,
    f_body_status, f_reset_motion_correction, f_on_ground, f_replace_action_entity, f_flies,
    f_flight_enabled, f_flight_traversal, f_level_flight, f_flight_area, f_flight_traversals_ahead, f_charge_destination,
    f_configure_charge, f_detonate, f_flight_bank, f_flight_anim_line, f_wound_disables_hit_group, f_clear_enemy
};

/* The entity side of the engine the AI calls also use: the node playing
 * (force_animation_via) and velocity (spline_clear's prediction). */
static void *c_resolve(uint32_t id) { return id < NENT && g_ent[id].live ? &g_ent[id] : NULL; }
static uint32_t c_spawn_id(void *e) { return e ? (uint32_t)idx_of(e) : SH_SCRIPT_SPAWN_ID_NONE; }
static int c_kind(void *e) { return ((fent *)e)->is_ai ? SH_SCRIPT_KIND_AI : SH_SCRIPT_KIND_OTHER; }
static int c_origin(void *e, float out[3]) { memcpy(out, ((fent *)e)->origin, 12); return 1; }
static int c_event(void *e, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int post)
{
    (void)args; (void)n; (void)post;
    if (ret) memset(ret, 0, sizeof *ret);
    if (ret && !strcmp(name, "getLinearVelocity")) { ret->type = 'v'; memcpy(ret->v, ((fent *)e)->vel, 12); }
    return 1;
}
static char *c_anim_node(void *e)
{
    if (!((fent *)e)->node[0]) return NULL;
    return _strdup(((fent *)e)->node);
}
/* the demon's md6Def tags: its aim tags only */
static int c_tag(void *e, const char *name, float pos[3], float axis[9])
{
    (void)axis;
    if (!((fent *)e)->is_ai || strncmp(name, "focus_aim", 9)) return 0;
    memcpy(pos, ((fent *)e)->origin, 12);
    return 1;
}
static const sh_script_engine g_common = {
    c_resolve, c_spawn_id, NULL, NULL, c_kind, c_origin, NULL, NULL, NULL, c_event,
    NULL, NULL, NULL, c_anim_node, NULL, NULL, NULL, f_ground, NULL, c_tag
};

/* ---------------------------------------------------------------- helpers */

static char g_log[32768];
static void log_cat(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) { strcat(g_log, line); strcat(g_log, "\n"); }
}
static const char *log_of(const char *salt)
{
    g_log[0] = 0;
    sh_script_log_read(salt, log_cat, NULL);
    return g_log;
}
static char g_stop[4096];
static const char *stop_of(const char *salt)
{
    HOS(g_stop, sh_script_stop_line_dup(salt));
    return g_stop;
}

/* ent(id): a handle to any entity (as a hook hands one over) */
static int t_ent(lua_State *L)
{
    uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    sh_script_handle h = sh_script_handles_find(id, NULL);
    sh_script_push_entity(L, h ? h : sh_script_handles_ref(id));
    return 1;
}

static void spawn(uint32_t id, const char *name)
{
    const char *names[1];
    names[0] = name;
    CHECK(sh_script_hooks_record(id, names, 1, NULL) != 0);
}

/* Two mods; ids: 1 an AI of mod A, 2 the player, 3 a non-AI of mod A, 4 an
 * AI of mod B. */
static void world(void)
{
    g_wall_x = 0; g_wall_top = 1000.0f; g_hole_x = 0; g_actor_x = 0;
    sh_script_api_anim_reset();
    memset(g_ent, 0, sizeof g_ent);
    g_events[0] = 0;
    g_frame = 0;
    g_ent[1].live = 1; g_ent[1].is_ai = 1;
    g_ent[1].nitems = 3;   /* claw (right hand), cannon (left), mortar (left) */
    g_ent[1].item[0] = "mods/aaaaaaaa/weapon/ai/brute/claw";
    g_ent[1].item_hand[0] = SH_AI_HAND_RIGHT;
    g_ent[1].item[1] = "mods/aaaaaaaa/weapon/ai/brute/cannon";
    g_ent[1].item_hand[1] = SH_AI_HAND_LEFT;
    g_ent[1].item[2] = "mods/aaaaaaaa/weapon/ai/brute/mortar";
    g_ent[1].item_hand[2] = SH_AI_HAND_LEFT;
    g_ent[2].live = 1; g_ent[2].origin[0] = 100; g_ent[2].origin[1] = 100;
    g_ent[3].live = 1;
    g_ent[4].live = 1; g_ent[4].is_ai = 1;
}

static int start(const char *a_body)
{
    sh_script_mod_desc d[2] = { { "aaaaaaaa", "Brute Mod" }, { "bbbbbbbb", "Other Mod" } };
    files_clear();
    file_add("aaaaaaaa", "main.lua", a_body);
    file_add("bbbbbbbb", "main.lua", "api = 1\n");
    world();
    sh_script_ai_reset();
    if (sh_script_map_start(d, 2, &g_src, 1, 0.0) != 2) return 0;
    spawn(1, "mods/aaaaaaaa/ai/brute");
    spawn(3, "mods/aaaaaaaa/prop/rock");
    spawn(4, "mods/bbbbbbbb/ai/imp");
    return 1;
}

static void tick(void)
{
    g_frame++;
    sh_script_api_frame();
    sh_script_tick(g_frame * 0.1, 0.1);
}

/* ------------------------------------------------------------------ tests */

static void test_catalogue(const char *registry_path)
{
    static char text[200000];
    FILE *f = fopen(registry_path, "rb");
    size_t n;
    int ev, rows = 0;
    CHECK(f != NULL);
    if (!f) return;
    n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    for (ev = 0; ev < SH_AI_EV_COUNT; ev++) {
        char *line = text, *next;
        int found = 0;
        for (; line && *line; line = next) {
            char name[96], fmt[32];
            int num;
            next = strchr(line, '\n');
            if (next) next++;
            if (*line == '#') continue;
            if (sscanf(line, "%d %95s %31s", &num, name, fmt) != 3) continue;
            if (ev == 0) rows++;
            if (strcmp(name, SH_AI_EVENTS[ev].name)) continue;
            found = 1;
            if (!strcmp(fmt, "-")) fmt[0] = 0;
            if (!sh_ai_event_format_ok(ev, fmt)) printf("format of %s is %s in the registry\n", name, fmt);
            CHECK(sh_ai_event_format_ok(ev, fmt));
        }
        if (!found) printf("%s is not in the registry\n", SH_AI_EVENTS[ev].name);
        CHECK(found);
    }
    CHECK(rows == 1611);
    CHECK(!sh_ai_event_format_ok(SH_AI_EV_MOVE_TO_POINT, "vifb"));
    CHECK(!sh_ai_event_format_ok(-1, ""));
}

static void test_args(void)
{
    sh_ai_arg a[3];
    int dummy;
    memset(a, 0, sizeof a);
    a[0].type = 'b'; a[1].type = 's'; a[1].s = "tag";
    CHECK(sh_ai_args_fit("bs", a, 2));
    CHECK(!sh_ai_args_fit("bs", a, 1));
    CHECK(!sh_ai_args_fit("is", a, 2));
    a[1].s = NULL;
    CHECK(!sh_ai_args_fit("bs", a, 2));
    a[0].type = '4'; a[0].ent = NULL; a[1].type = 's'; a[1].s = "x";
    CHECK(sh_ai_args_fit("4s", a, 2));
    a[0].ent = &dummy;
    CHECK(!sh_ai_args_fit("4s", a, 2));
    a[0].type = 'e';
    CHECK(sh_ai_args_fit("e", a, 1));
    a[0].ent = NULL;
    CHECK(!sh_ai_args_fit("e", a, 1));
    CHECK(sh_ai_args_fit("", NULL, 0));
}

static void test_move_state(void)
{
    sh_ai_move m;
    memset(&m, 0, sizeof m);
    sh_ai_move_issue(&m, 10);
    /* a forced via: wait for the node, ask for the destination once it plays, done when the destination plays */
    CHECK(sh_ai_force_via_next(0, 0, 10, 600) == SH_AI_FORCE_VIA_WAIT);
    CHECK(sh_ai_force_via_next(0, 0, 601, 600) == SH_AI_FORCE_VIA_DONE);            /* never seen: given up */
    CHECK(sh_ai_force_via_next(SH_SCRIPT_ANIM_VIA_IN, 0, 3, 600) == SH_AI_FORCE_VIA_ASK_DEST);
    CHECK(sh_ai_force_via_next(SH_SCRIPT_ANIM_VIA_IN, 1, 5000, 600) == SH_AI_FORCE_VIA_WAIT);   /* a long clip is waited for */
    CHECK(sh_ai_force_via_next(SH_SCRIPT_ANIM_VIA_IN | SH_SCRIPT_ANIM_VIA_OUT, 0, 9, 600) == SH_AI_FORCE_VIA_ASK_DEST);
    CHECK(sh_ai_force_via_next(SH_SCRIPT_ANIM_VIA_IN | SH_SCRIPT_ANIM_DEST, 1, 9, 600) == SH_AI_FORCE_VIA_DONE);
    /* a parked demon stays the script's except while dead, or while a pain reaction is asked for or playing */
    CHECK(sh_ai_park_holds(1, 0, 0) == 1);
    /* the alert cycle codes a park opens for: pain, light pain, the two staggers, dying; nothing else */
    CHECK(sh_ai_fsm_code_yields(232) && sh_ai_fsm_code_yields(233) && sh_ai_fsm_code_yields(237));
    CHECK(sh_ai_fsm_code_yields(238) && sh_ai_fsm_code_yields(242));
    CHECK(!sh_ai_fsm_code_yields(0) && !sh_ai_fsm_code_yields(234) && !sh_ai_fsm_code_yields(240));
    CHECK(!sh_ai_fsm_code_yields(228) && !sh_ai_fsm_code_yields(243));
    /* a refused start is asked again while the demon lives, nothing plays and the time is not up */
    CHECK(sh_ai_pain_take_next(1, 0, 1000, 1250) == 1 && sh_ai_pain_take_next(1, 0, 1250, 1250) == 1);
    CHECK(sh_ai_pain_take_next(1, 0, 1251, 1250) == 0);
    CHECK(sh_ai_pain_take_next(1, 7, 1000, 1250) == 0);
    /* a script's pain request: only over a weaker pain (Eternal's wound pain), never PAIN_NONE or out of range */
    {
        const char *why = NULL;
        CHECK(sh_ai_request_pain_admits(6, 0, &why) == 1 && why == NULL);          /* falter: no pain */
        CHECK(sh_ai_request_pain_admits(6, 1, &why) == 1);                         /* over a twitch */
        CHECK(sh_ai_request_pain_admits(6, 6, &why) == 0 && why != NULL);          /* already faltering */
        CHECK(sh_ai_request_pain_admits(6, 9, &why) == 0);                         /* staggered */
        CHECK(sh_ai_request_pain_admits(9, 9, &why) == 0 && sh_ai_request_pain_admits(9, 10, &why) == 0);
        CHECK(sh_ai_request_pain_admits(0, 0, &why) == 0 && sh_ai_request_pain_admits(14, 0, &why) == 0);
        CHECK(sh_ai_request_pain_admits(11, 0, &why) == 1);                        /* a knockdown may be asked */
        CHECK(sh_ai_request_pain_admits(12, 0, &why) == 0 && sh_ai_request_pain_admits(13, 0, &why) == 0);   /* deaths */
    }
    CHECK(sh_ai_pain_take_next(0, 0, 1000, 1250) == 0);
    CHECK(sh_ai_park_holds(0, 0, 0) == 0);          /* dead: the engine's dying cycle takes it */
    CHECK(sh_ai_park_holds(1, 1, 0) == 0);          /* this frame's damage asked for a pain */
    CHECK(sh_ai_park_holds(1, 0, 6) == 0);          /* PAIN_FALTER is playing */
    CHECK(sh_ai_park_holds(1, 0, 9) == 0);          /* PAIN_STAGGER is playing */
    CHECK(sh_ai_park_holds(0, 1, 6) == 0);
    /* the dying park's move into ac_default: the state found by its name among the FSM's states, and the move
     * record the engine's entrance move builds (zeroed, the target at +0x10, idTransitionCode's vtable at +0x20,
     * code 5 at +0x28) */
    {
        static const char *const states[] = { "ExecuteDoomscript", NULL, "ac_pain_or_death", "ac_default", "ac_Dying" };
        unsigned char rec[SH_AI_FSM_MOVE_SIZE];
        void *vt = (void *)(uintptr_t)0x142000123u, *target = (void *)(uintptr_t)0x2000456u, *p = NULL;
        int code = 0, k, rest = 0;
        CHECK(sh_ai_fsm_state_find(states, 5, "ac_default") == 3);
        CHECK(sh_ai_fsm_state_find(states, 5, "ExecuteDoomscript") == 0);
        CHECK(sh_ai_fsm_state_find(states, 3, "ac_default") == -1);   /* only the first n */
        CHECK(sh_ai_fsm_state_find(states, 5, "ac_Default") == -1);   /* exact */
        CHECK(sh_ai_fsm_state_find(NULL, 5, "ac_default") == -1 && sh_ai_fsm_state_find(states, 5, NULL) == -1);
        memset(rec, 0xCC, sizeof rec);
        sh_ai_fsm_move_init(rec, vt, target);
        memcpy(&p, rec + 0x10, 8); CHECK(p == target);
        memcpy(&p, rec + 0x20, 8); CHECK(p == vt);
        memcpy(&code, rec + 0x28, 4); CHECK(code == 5);
        for (k = 0; k < (int)sizeof rec; k++)
            if ((k < 0x10 || k >= 0x18) && (k < 0x20 || k >= 0x2C) && rec[k]) rest++;
        CHECK(rest == 0 && SH_AI_FSM_MOVE_SIZE == 0x48u);
    }
    CHECK(sh_ai_move_step(&m, 0, 10) == SH_AI_MOVE_RUNNING);   /* the command takes effect next think */
    CHECK(sh_ai_move_step(&m, 1, 11) == SH_AI_MOVE_RUNNING);
    CHECK(sh_ai_move_step(&m, 3, 20) == SH_AI_MOVE_RUNNING);
    CHECK(sh_ai_move_step(&m, 0, 21) == SH_AI_MOVE_ARRIVED);
    CHECK(sh_ai_move_step(&m, 2, 22) == SH_AI_MOVE_ARRIVED);   /* stays done until the next command */
    sh_ai_move_issue(&m, 30);
    CHECK(sh_ai_move_step(&m, 1, 31) == SH_AI_MOVE_RUNNING);
    CHECK(sh_ai_move_step(&m, 6, 32) == SH_AI_MOVE_FAILED);
    sh_ai_move_issue(&m, 40);
    CHECK(sh_ai_move_step(&m, 0, 41) == SH_AI_MOVE_RUNNING);
    CHECK(sh_ai_move_step(&m, 0, 40 + SH_AI_MOVE_SETTLE) == SH_AI_MOVE_ARRIVED);   /* already there */
}

static void test_geometry(void)
{
    float from[3] = { 0, 0, 0 }, left[3] = { 0, 10, 0 }, behind[3] = { -10, 0, 0 }, ring[4][3];
    float c[3] = { 100, 0, 5 }, toward[3] = { 0, 0, 0 };
    CHECK(fabsf(sh_ai_angle_to(from, 0, left) - 90) < 1e-3f);
    CHECK(fabsf(sh_ai_angle_to(from, 90, left)) < 1e-3f);
    CHECK(fabsf(sh_ai_angle_to(from, 0, behind) - 180) < 1e-3f);
    CHECK(fabsf(sh_ai_angle_to(from, 270, left) - 180) < 1e-3f || fabsf(sh_ai_angle_to(from, 270, left) + 180) < 1e-3f);
    sh_ai_ring(c, toward, 50, 4, ring);
    CHECK(fabsf(ring[0][0] - 50) < 1e-3f && fabsf(ring[0][1]) < 1e-3f && ring[0][2] == 5);
    CHECK(fabsf(ring[2][0] - 150) < 1e-3f);
    CHECK(sh_ai_position_score(300, 400, 1000, 0.5f) == 600);
    CHECK(!strcmp(sh_ai_awareness_name(3), "confirmed") && !strcmp(sh_ai_awareness_name(0), "unaware"));
    CHECK(sh_ai_awareness_name(7) == NULL);
}

static void test_commands(void)
{
    const char *log;
    CHECK(start("api = 1\non.think('ai/brute',function(e) print(tostring(e:is_on_ground())) end)\n"));
    for (ground_state = -1; ground_state <= 1; ground_state++) tick();
    CHECK(strstr(log_of("aaaaaaaa"), "nil\n") && strstr(log_of("aaaaaaaa"), "false\n") && strstr(log_of("aaaaaaaa"), "true\n"));
    sh_script_map_end();
    CHECK(start("api = 1\non.think('ai/brute',function(e) print(tostring(e:reset_motion_correction())) end)\n"));
    tick();
    CHECK(strstr(g_events, "reset_correction\n") && strstr(log_of("aaaaaaaa"), "true\n"));
    sh_script_map_end();
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then\n"
        "    assert(self:move_to({x = 10, y = 20, z = 0}) == true)\n"
        "    print('done1 ' .. tostring(self:move_done()))\n"
        "  elseif step == 2 then\n"
        "    self:move_to({30, 40, 0}, 24, { run = true })\n"
        "    self:face(ent(2))\n"
        "    self:face({x = 0, y = 50, z = 0})\n"
        "    ai_anim(self, 'melee')\n"
        "    ai_anim(self, 'attacks/throw', 'attacks/throw_into')\n"
        "    ai_anim(self, 'idle', nil, 200)\n"
        "    self:set_enemy()\n"
        "    assert(self:set_enemy(ent(2)))\n"
        "    assert(self:set_enemy(nil,{player=3}))\n"
        "    assert(self:set_enemy(ent(2),{lock=false}))\n"
        "    assert(self:set_enemy(nil,{clear=true}))\n"
        "    self:aim_at(ent(2))\n"
        "    self:aim_at(nil)\n"
        "    self:trigger(true)\n"
        "    self:trigger(false)\n"
        "    self:trigger(true, 'left')\n"
        "    self:trigger(false, 'left')\n"
        "    self:equip(2)\n"
        "    self:laser('laser_sources', true)\n"
        "    self:laser_sweep('rain')\n"
        "    self:laser_state('main_beam', false)\n"
        "    self:focus_tag('focus_aim_idle')\n"
        "    self:focus_tag(nil)\n"
        "    self:stop()\n"
        "    print('stopped ' .. tostring(self:move_done()))\n"
        "  end\n"
        "end)\n"));
    tick();
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "done1 false") != NULL);
    CHECK(strstr(log, "stopped true") != NULL);
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    CHECK(g_ent[1].parked);
    /* the park and the abort flags come once, before the first command */
    CHECK(strstr(g_events, "park\n1:setScriptAbort(0,0)\n1:setScriptAbortFlags(0,0)\n"
                           "1:ssaction_SetWalkState(1)\n1:ssaction_MoveToPoint(10 20 0,2,0.1,0,0 0 0)\n") == g_events);
    CHECK(strstr(strstr(g_events, "MoveToPoint") + 1, "setScriptAbort") == NULL);
    CHECK(strstr(g_events, "1:ssaction_SetWalkState(2)\n1:ssaction_MoveToPoint(30 40 0,2,24,0,0 0 0)\n") != NULL);
    CHECK(strstr(g_events, "1:setFocus(e2,0,1,3)\n") != NULL);
    CHECK(strstr(g_events, "1:ssaction_MoveToPoint(0 0 0,2,0.1,1,0 1 0)\n") != NULL);
    CHECK(strstr(g_events, "1:ssaction_ChangeAnimState(0,melee,0)\n") != NULL);
    CHECK(strstr(g_events, "1:ssaction_ChangeAnimStateVia(0,attacks/throw,attacks/throw_into,0)\n") != NULL);
    CHECK(strstr(g_events, "1:ssaction_ForceAnimState(0,idle,200,0)\n") != NULL);
    CHECK(strstr(g_events, "1:setPlayerEnemy(0)\n1:setEnemy(e2,1)\n1:setPlayerEnemy(3)\n1:setEnemy(e2,0)\n") != NULL);
    CHECK(strstr(g_events, "1:setEnemy(e2,0)\nclear_enemy\n") != NULL);
    CHECK(strstr(g_events, "1:clearAimFocus()\n1:clearLookFocus()\n") != NULL);
    CHECK(strstr(g_events, "1:setFocus(e2,1,1,3)\n1:clearAimFocus()\n") != NULL);
    CHECK(strstr(g_events, "1:pullTriggerRight()\n1:releaseTriggerRight()\n1:pullTriggerLeft()\n"
                           "1:releaseTriggerLeft()\n1:equipInventoryItemByIndex(2)\n") != NULL);
    CHECK(strstr(g_events, "1:setLaserState(1,laser_sources)\n1:ae_startLaserSweep(noanim,rain)\n"
                           "1:ae_setLaserState(noanim,0,main_beam)\n") != NULL);
    CHECK(strstr(g_events, "1:ae_setOverrideFocusTagName(noanim,0,focus_aim_idle)\n1:ae_clearOverrideFocusTag(noanim,0)\n") != NULL);
    CHECK(strstr(g_events, "1:ssaction_Idle(0,1)\n") != NULL);
    sh_script_map_end();
}

static void test_vertical_point_arrival(void)
{
    int flies;
    for (flies = 0; flies <= 1; ++flies) {
        CHECK(start("api = 1\nlocal first=true\non.think('ai/brute',function(e)\n"
                    " if first then e:move_to({x=0,y=0,z=128},16);first=false end\n"
                    " print(tostring(e:move_done()))\nend)\n"));
        g_ent[1].flies = flies;
        g_ent[1].move_status = 2;
        tick();
        g_ent[1].origin[2] = 120;
        tick();
        CHECK(strstr(log_of("aaaaaaaa"), flies ? "false\ntrue\n" : "true\ntrue\n") != NULL);
        sh_script_map_end();
    }
}

static void test_flight_controller(void)
{
    sh_ai_flight_node nodes[4] = {0};
    nodes[0].traversal = nodes[1].traversal = nodes[3].traversal = -1;
    CHECK(sh_ai_route_has_traversal(nodes, 4, 0));
    CHECK(sh_ai_route_has_traversal(nodes, 4, 3));
    CHECK(!sh_ai_route_has_traversal(nodes, 4, 4));
    CHECK(!sh_ai_route_has_traversal(nodes, 0, 0));
    CHECK(start("api = 1\non.think('ai/brute',function(e)\n"
                "local aim=e:charge_destination()\n"
                "print('bank',tostring(e:flight_bank()))\n"
                "print('charge',e:configure_charge({maxSpeed=1800,acceleration=2000,arrivalRadius=50,explosionRadius=100,"
                "trackingDuration=.8,facingBasedTrackingDelay=.05,maxStuckTime=.1,trackingAngle=5}),e:detonate())\n"
                "print(tostring(e:flight_enabled()),tostring(e:flight_enabled(false)),tostring(e:flight_traversal()),tostring(e:level_flight()),tostring(e:flight_traversals_ahead()),tostring(aim and aim.z))\n"
                "end)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "nil\tnil\tnil\tfalse\tnil\tnil") != NULL);
    CHECK(strstr(log_of("aaaaaaaa"), "charge\tfalse\tfalse") != NULL);
    CHECK(strstr(log_of("aaaaaaaa"), "bank\tnil") != NULL);
    g_ent[1].flies = g_ent[1].flight_enabled = g_ent[1].flight_traversal = 1;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "true\tfalse\ttrue\ttrue\tfalse\t13") != NULL);
    CHECK(strstr(log_of("aaaaaaaa"), "charge\ttrue\ttrue") != NULL);
    CHECK(strstr(log_of("aaaaaaaa"), "bank\t-0.5") != NULL);
    CHECK(!g_ent[1].flight_enabled);
    sh_script_map_end();
}

static void test_flight_area(void)
{
    sh_flight_cell halves[2] = {0};
    sh_flight_parent parents[2] = {0};
    float from[3] = {0, 0, 300}, end[3] = {0, 200, 300};
    for (int i=0; i<2; ++i) {
        halves[i].center[1] = (float)(50 + i*100);
        halves[i].center[2] = 300;
        halves[i].half[0] = halves[i].half[1] = halves[i].half[2] = 50;
        parents[i].cell = halves[i];
        parents[i].cell.monster = i ? 4 : 2;
    }
    CHECK(sh_flight_line(parents, 2, 6, from, end));
    CHECK(!sh_flight_line(parents, 2, 2, from, end));
    CHECK(sh_flight_line(parents, 2, 2, from, from));
    parents[0].cell.monster = 1;
    parents[0].cell.center[1] = parents[0].cell.half[1] = 100;
    parents[0].children = halves; parents[0].count = parents[0].capacity = 2;
    CHECK(sh_flight_line(parents, 1, 16, from, end));
    halves[1].half[1] -= 0.125f;
    CHECK(!sh_flight_line(parents, 1, 16, from, end));
    CHECK(!sh_flight_line(NULL, 0, 16, from, end));
    CHECK(start("api = 1\non.think('ai/brute',function(e)\n"
                "local p=e:flight_area({10,2,3})\n"
                "if not p then print('no volume'); return end\n"
                "assert(p.x==10 and p.y==2 and p.z==3)\n"
                "assert(e:flight_area({x=14,y=2,z=3})==nil)\n"
                "assert(e:flight_area({14,2,3},4)==nil)\n"
                "p=e:flight_area({14,2,3},4.01)\n"
                "assert(p.x==10 and p.y==2 and p.z==3)\n"
                "assert(not pcall(function() e:flight_area({0,0,0},-1) end))\n"
                "assert(not pcall(function() e:flight_area({0,0},1) end))\n"
                "print('projected')\nend)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "no volume") != NULL);
    g_ent[1].flies = 1;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "projected") != NULL);
    sh_script_map_end();
}

static void test_move_done_and_follow(void)
{
    const char *log;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:move_to_entity(ent(2)) end\n"
        "  if step == 3 then self:move_to_entity(ent(2)) end\n"
        "  local d, f = self:move_done()\n"
        "  print('step ' .. step .. ' ' .. tostring(d) .. ' ' .. tostring(f))\n"
        "end)\n"));
    tick();                                   /* step 1: order, status 0 */
    g_ent[1].move_status = 2; tick();         /* step 2: under way */
    g_ent[2].origin[0] = 110; tick();         /* step 3: target moved 10: no new order */
    g_ent[2].origin[0] = 200; g_ent[1].move_status = 0; tick();   /* step 4: arrived */
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "step 1 false false\nstep 2 false false\nstep 3 false false\nstep 4 true false\n") != NULL);
    {
        int moves = 0;
        const char *p = g_events;
        while ((p = strstr(p, "ssaction_MoveToPoint")) != NULL) { moves++; p++; }
        CHECK(moves == 1);
    }
    sh_script_map_end();

    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:move_to({x = 500, y = 0, z = 0}) end\n"
        "  local d, f = self:move_done()\n"
        "  print('m ' .. step .. ' ' .. tostring(d) .. ' ' .. tostring(f))\n"
        "end)\n"));
    tick();
    g_ent[1].move_status = 1; tick();
    g_ent[1].move_status = 7; tick();
    CHECK(strstr(log_of("aaaaaaaa"), "m 1 false false\nm 2 false false\nm 3 true true\n") != NULL);
    sh_script_map_end();
}

static void test_entity_pursuit_waits_for_native_completion(void)
{
    const char *command;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then\n"
        "    assert(math.abs(self:angle_to(ent(2)) - 109) < 0.1)\n"
        "    assert(self:pursue(ent(2), {radius=236.22}))\n"
        "  end\n"
        "  print('pursuit ' .. step .. ' ' .. tostring(self:move_done()))\n"
        "  if step == 3 then assert(self:pursue(ent(2), {radius=8, stop_at_target=true})) end\n"
        "end)\n"));
    g_ent[2].origin[0] = -75.64f;
    g_ent[2].origin[1] = 219.67f;
    g_ent[2].origin[2] = 0;
    g_ent[1].move_status = 1;
    tick();
    g_ent[2].origin[0] += 125; tick();
    g_ent[1].move_status = 0; tick();
    CHECK(strstr(log_of("aaaaaaaa"), "pursuit 1 false\npursuit 2 false\npursuit 3 true\n") != NULL);
    command = strstr(g_events, "ssaction_MoveToEntity(e2,1,236.22,0,0 0 0)");
    CHECK(command != NULL && strstr(command + 1, "ssaction_MoveToEntity(e2,2,8,0,0 0 0)") != NULL);
    CHECK(strstr(g_events, "ssaction_MoveToPoint") == NULL && strstr(g_events, "ssaction_Idle") == NULL);
    sh_script_map_end();
}

static void test_pursuit_action_context(void)
{
    CHECK(start(
        "api = 1\nlocal s = 0\non.think('ai/brute', function(self)\n"
        "  s = s + 1\n"
        "  if s == 1 or s == 6 or s == 8 or s == 10 then assert(self:pursue(ent(2)))\n"
        "  elseif s == 2 then assert(not self:pursue(ent(3)))\n"
        "  elseif s == 3 or s == 7 then assert(self:pursue(ent(3)))\n"
        "  elseif s == 4 or s == 5 or s == 9 then assert(self:release())\n"
        "  elseif s == 11 then self:stop() end\n"
        "end)\n"));
    tick(); CHECK(g_ent[1].action_entity == 2);
    g_ent[1].refuse_entity_move = 1;
    tick(); CHECK(g_ent[1].action_entity == 2);
    g_ent[1].refuse_entity_move = 0;
    tick(); CHECK(g_ent[1].action_entity == 3);
    g_ent[1].action_entity = 4;  /* A native action has taken over. */
    tick(); CHECK(g_ent[1].action_entity == 4);
    tick(); CHECK(g_ent[1].action_entity == 4);
    tick(); CHECK(g_ent[1].action_entity == 4);
    g_ent[1].action_entity = 0;
    tick(); CHECK(g_ent[1].action_entity == 3);
    g_ent[3].live = 0;
    tick(); CHECK(g_ent[1].action_entity == 2);
    tick(); CHECK(g_ent[1].action_entity == 0);
    tick(); CHECK(g_ent[1].action_entity == 2);
    tick(); CHECK(g_ent[1].action_entity == 0);
    sh_script_map_end();

    CHECK(start("api = 1\non.think('ai/brute',function(e) assert(e:pursue(ent(2))) end)\n"));
    tick(); CHECK(g_ent[1].action_entity == 2);
    sh_script_ai_set_engine(NULL);
    CHECK(g_ent[1].action_entity == 0);
    sh_script_ai_reset();
    sh_script_ai_set_engine(&g_fake);
    tick(); CHECK(g_ent[1].action_entity == 2);
    sh_script_map_end();
    CHECK(g_ent[1].action_entity == 0);
}

static void test_queries(void)
{
    const char *log;
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  print(tostring(self:clear_walk_line(ent(2))) .. ' ' .. tostring(self:clear_walk_line({x=80,y=0,z=0})))\n"
        "end)\n"));
    g_actor_x = 12;
    tick();
    g_wall_x = 25;
    tick();
    g_wall_x = 0;
    g_hole_x = 60;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "true true\nfalse false\nfalse false\n") != NULL);
    g_actor_x = g_hole_x = 0;
    sh_script_map_end();
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then\n"
        "    print('enemy ' .. tostring(self:enemy()))\n"
        "    local scale, global, gk=self:combat_mods(); assert(scale==0 and global==0 and not gk)\n"
        "    local at, enabled=self:stagger_policy(); assert(enabled==false and at==0)\n"
        "    print('aware ' .. tostring(self:aware()) .. ' ' .. tostring(self:awareness()))\n"
        "  else\n"
        "    local e = self:enemy()\n"
        "    local scale, global, gk=self:combat_mods(); assert(scale==3 and global==2 and gk)\n"
        "    local at, enabled=self:stagger_policy(); assert(enabled and at==0.25)\n"
        "    print('same ' .. tostring(e == ent(2)))\n"
        "    print('see ' .. tostring(self:can_see(e)))\n"
        "    print('aware ' .. tostring(self:aware()) .. ' ' .. self:awareness() .. ' ' .. self:awareness(ent(4)))\n"
        "    print(string.format('angle %.1f', self:angle_to(e)))\n"
        "    print('path ' .. tostring(self:path_length({x = 30, y = 40, z = 0})) .. ' ' .. tostring(self:can_reach(e)))\n"
        "    print('path2 ' .. tostring(self:path_length(e)))\n"
        "    local p, why = self:find_position({ min = 100, max = 300, ideal = 200, count = 4 })\n"
        "    print('pos ' .. (p and string.format('%.0f %.0f', p.x, p.y) or why))\n"
        "    print('trigger ' .. tostring(self:trigger_pulled()))\n"
        "  end\n"
        "end)\n"));
    tick();
    g_ent[1].enemy = 2; g_ent[1].visible = 1; g_ent[1].awareness = 3; g_ent[1].path_ready = 1; g_ent[1].trigger = 1;
    memcpy((unsigned char *)&g_ent[1] + 0x23d68, &(float){1.5f}, sizeof(float));
    memcpy((unsigned char *)&g_ent[1] + 0x23d6c, &(float){2.0f}, sizeof(float));
    memcpy((unsigned char *)&g_ent[1] + 0xbeac, &(uint32_t){0xffffefffu}, sizeof(uint32_t));
    ((unsigned char *)&g_ent[1])[0xc2b0] = 1;
    memcpy((unsigned char *)&g_ent[1] + 0xc2b4, &(float){0.25f}, sizeof(float));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "enemy nil\naware false nil\n") != NULL);
    CHECK(strstr(log, "same true\nsee true\naware true confirmed confirmed\n") != NULL);
    CHECK(strstr(log, "angle 45.0\n") != NULL);
    CHECK(strstr(log, "path nil true\n") != NULL);       /* searching on the first ask, found on the second */
    CHECK(strstr(log, "path2 200.0\n") != NULL);
    CHECK(strstr(log, "pos ") != NULL && strstr(log, "pos none") == NULL && strstr(log, "pos searching") == NULL);
    CHECK(strstr(log, "trigger true\n") != NULL);
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    sh_script_map_end();

    /* no path anywhere */
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  local n, why = self:path_length({x = 1, y = 1, z = 1})\n"
        "  print('nopath ' .. tostring(n) .. ' ' .. why .. ' ' .. tostring(self:can_reach({x = 1, y = 1, z = 1})))\n"
        "  print('fp ' .. select(2, self:find_position({ target = {x = 0, y = 0, z = 0} })))\n"
        "end)\n"));
    g_ent[1].path_none = 1;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "nopath nil no path false\nfp none\n") != NULL);
    sh_script_map_end();
}

static void expect_stop(const char *body, const char *phrase)
{
    char script[1024];
    snprintf(script, sizeof script, "api = 1\non.think('ai/brute', function(self)\n%s\nend)\n", body);
    CHECK(start(script));
    tick();
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_STOPPED);
    if (!strstr(stop_of("aaaaaaaa"), phrase)) printf("stop line: %s\n", stop_of("aaaaaaaa"));
    CHECK(strstr(stop_of("aaaaaaaa"), phrase) != NULL);
    CHECK(strstr(stop_of("aaaaaaaa"), "scripts\\main.lua line 3") != NULL);
    CHECK(strstr(stop_of("aaaaaaaa"), "attempt to") == NULL);
    CHECK(strstr(g_events, "park") == NULL);   /* nothing reached the engine */
    sh_script_map_end();
}

static void test_refusals(void)
{
    expect_stop("ent(3):move_to({x = 1, y = 2, z = 3})", "\"move_to\" works only on a demon, and this entity is not one");
    expect_stop("self:move_to(nil)", "\"move_to\" needs a position (a table with x, y and z), got nothing");
    expect_stop("self:move_to({x = 1, y = 'a', z = 3})", "\"move_to\" needs a position with a number for y");
    expect_stop("self:move_to({x = 1, y = 2, z = 3}, 5, { fly = true })",
                "\"move_to\" knows the options run, strafe and aim_while_moving, not \"fly\"");
    expect_stop("self:face(42)", "\"face\" needs a position");
    expect_stop("self:focus_tag('arm_hand_lf')", "\"focus_tag\": \"arm_hand_lf\" is not a tag of this demon's md6Def "
                "(the game aims only at tags, not joints)");
    expect_stop("self:equip(-1)", "\"equip\" needs an inventory index of 0 or more, got -1");
    expect_stop("self:laser('a b', true)", "\"laser\": \"a b\" is not a usable name");
    expect_stop("self:set_enemy(nil,{player=4})", "set_enemy needs a player selection");
    expect_stop("self:set_enemy(ent(2),{clear=true})", "cannot clear and select");
    expect_stop("self:find_position({ min = 10, max = 5 })", "\"find_position\": max must not be less than min");
}

/* A tag, laser or pain string name is any length the decl gives it: it reaches the engine whole. */
static void test_long_tag_names(void)
{
    char want[600];
    int i;
    CHECK(start(
        "api = 1\n"
        "local done = false\n"
        "on.think('ai/brute', function(self)\n"
        "  if not done then\n"
        "    done = true\n"
        "    self:laser(string.rep('laser_source_', 30), true)\n"
        "    self:laser_sweep(string.rep('sweep', 40))\n"
        "    self:pain_string(string.rep('combo', 50))\n"
        "  end\n"
        "end)\n"));
    tick();
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    strcpy(want, "1:setLaserState(1,");
    for (i = 0; i < 30; i++) strcat(want, "laser_source_");
    strcat(want, ")\n");
    CHECK(strstr(g_events, want) != NULL);
    strcpy(want, "1:ae_startLaserSweep(noanim,");
    for (i = 0; i < 40; i++) strcat(want, "sweep");
    strcat(want, ")\n");
    CHECK(strstr(g_events, want) != NULL);
    want[0] = 0;
    for (i = 0; i < 50; i++) strcat(want, "combo");
    CHECK(strcmp(g_ent[1].pain, want) == 0);
    sh_script_map_end();
    expect_stop("self:laser('', true)", "\"laser\" needs a laser tag");
}

static void test_turn_done(void)
{
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then print('t0 ' .. tostring(self:turn_done())) self:face(ent(2)) end\n"
        "  print('t' .. step .. ' ' .. tostring(self:turn_done()))\n"
        "  if step == 3 then self:face({x = 0, y = -50, z = 0}) print('tp ' .. tostring(self:turn_done())) end\n"
        "end)\n"));
    tick();                          /* facing 0, the player at 45 degrees */
    g_ent[1].yaw = 40; tick();       /* within 10 degrees */
    g_ent[1].yaw = -90; tick();      /* then a position straight to its right */
    CHECK(strstr(log_of("aaaaaaaa"), "t0 true\nt1 false\nt2 true\nt3 false\ntp true\n") != NULL);
    sh_script_map_end();
}

static void test_removed_and_unavailable(void)
{
    CHECK(start(
        "api = 1\n"
        "local kept\n"
        "on.think('ai/brute', function(self)\n"
        "  if not kept then kept = self return end\n"
        "end)\n"
        "on.think('prop/rock', function(self)\n"
        "  if kept then print('policy ' .. tostring(kept:stagger_policy())) end\n"
        "  if kept then print('removed ' .. tostring(kept:move_to({x = 1, y = 1, z = 1})) .. ' ' .. tostring(kept:enemy()) .. ' ' .. tostring(kept:native_follow_path())) end\n"
        "end)\n"));
    tick();
    g_ent[1].live = 0;
    g_order.kind = SH_AI_ORDER_PATH;
    g_order_reads = 0;
    tick();
    tick();
    {
        const char *log = log_of("aaaaaaaa");
        CHECK(strstr(log, "removed false nil false") != NULL);
        CHECK(strstr(log, "policy nil") != NULL);
    }
    CHECK(g_order_reads == 0 && g_order.kind == SH_AI_ORDER_PATH);
    g_order.kind = SH_AI_ORDER_NONE;
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    sh_script_map_end();

    sh_script_ai_set_engine(NULL);
    CHECK(start("api = 1\non.think('ai/brute', function(self) self:stop() end)\n"));
    tick();
    CHECK(strstr(stop_of("aaaaaaaa"), "\"stop\" is not available in this session") != NULL);
    sh_script_map_end();
    sh_script_ai_set_engine(&g_fake);
}

/* ------------------------------------------- the calls the brain needs */

static void test_brain_pure(void)
{
    char bad[64];
    float a[3] = { 0, 0, 0 }, b[3] = { 100, 0, 0 }, o[3], pts[8][3], tt[40], tv[40], many[42][3];
    sh_ai_table tb;
    int n, k;
    printf("-- the brain's calls: words, names, curves\n");
    CHECK(sh_ai_tests_parse("TF_BOUNDS TF_NAV_ENDPOINT", bad, sizeof bad) == (SH_AI_TF_BOUNDS | SH_AI_TF_NAV_ENDPOINT));
    CHECK(sh_ai_tests_parse("VALIDATE_ANIM_DELTA", bad, sizeof bad) == SH_AI_TF_ANIM_DELTA);
    CHECK(sh_ai_tests_parse("TF_BOUNDS TF_FLY", bad, sizeof bad) == 0 && !strcmp(bad, "TF_FLY"));
    CHECK(sh_ai_tests_parse("", bad, sizeof bad) == 0 && bad[0] == 0);
    CHECK(!strcmp(sh_ai_monster_name(0), "AI_MONSTER_NONE"));
    CHECK(!strcmp(sh_ai_monster_name(1), "AI_MONSTER_GENERIC"));
    CHECK(!strcmp(sh_ai_monster_name(65536), "AI_MONSTER_BARON"));
    CHECK(!strcmp(sh_ai_monster_name(4194304), "AI_MONSTER_SPIDER_MASTERMIND"));
    CHECK(sh_ai_monster_name(3) == NULL && sh_ai_monster_name(1u << 23) == NULL);
    CHECK(sh_ai_position_kind("superior") == SH_AI_POS_SUPERIOR && sh_ai_position_kind(NULL) == SH_AI_POS_ANY);
    CHECK(sh_ai_position_kind("best") == -1);
    sh_ai_line_offset(a, b, 0.5f, 10, 90, o);           /* to the left of +x is +y */
    CHECK(fabsf(o[0] - 50) < 1e-3f && fabsf(o[1] - 10) < 1e-3f && fabsf(o[2]) < 1e-3f);
    sh_ai_line_offset(a, b, 0.5f, 10, -90, o);
    CHECK(fabsf(o[1] + 10) < 1e-3f);
    sh_ai_line_offset(a, b, 0.25f, 10, 0, o);           /* roll 0: up */
    CHECK(fabsf(o[0] - 25) < 1e-3f && fabsf(o[2] - 10) < 1e-3f);
    memset(&tb, 0, sizeof tb);
    tb.t = tt; tb.v = tv;
    tb.n = 3; tb.t[0] = 0.25f; tb.v[0] = 0.2f; tb.t[1] = 0.5f; tb.v[1] = 0.4f; tb.t[2] = 1.0f; tb.v[2] = 0;
    CHECK(fabsf(sh_ai_table_at(&tb, 0.125f) - 0.1f) < 1e-5f);   /* from 0 at the start */
    CHECK(fabsf(sh_ai_table_at(&tb, 0.375f) - 0.3f) < 1e-5f);
    CHECK(fabsf(sh_ai_table_at(&tb, 1.0f)) < 1e-5f);
    n = sh_ai_spline_points(a, b, &tb, 90, pts, 8);
    CHECK(n == 4);                                        /* the ends and the two inner knots */
    CHECK(fabsf(pts[1][0] - 25) < 1e-3f && fabsf(pts[1][1] - 20) < 1e-3f);   /* 0.2 x 100 to the left */
    CHECK(fabsf(pts[2][0] - 50) < 1e-3f && fabsf(pts[2][1] - 40) < 1e-3f);
    CHECK(pts[3][0] == 100 && pts[3][1] == 0);
    /* 40 knots: every one is a point of the curve */
    for (k = 0; k < 40; k++) { tt[k] = (k + 1) / 41.0f; tv[k] = 0.1f; }
    tb.n = 40;
    n = sh_ai_spline_points(a, b, &tb, 90, many, tb.n + 2);
    CHECK(n == 42 && many[41][0] == 100 && fabsf(many[40][1] - 10) < 1e-3f);
}

/* The compositions over the fake primitives: the demon (1) at the origin
 * facing +x, its enemy (2) 600 inches ahead. */
static void test_compositions(void)
{
    sh_ai_position_query q;
    sh_ai_spline_query sq;
    float out[3], pts[20][3], st_t[2], st_v[2];
    int idx = -1, n = 0;
    printf("-- the compositions: animation_fits, firing_position, spline_clear\n");
    world();
    g_ent[1].enemy = 2;
    g_ent[2].origin[0] = 600; g_ent[2].origin[1] = 0;
    g_ent[2].yaw = 180;                                   /* the enemy looks back at the demon */
    /* animation_fits: both side steps fit an open floor; the first one is the answer */
    g_ent[1].flies = 1; g_ent[1].origin[2] = 300;
    CHECK(sh_ai_anim_valid_run(&g_fake,&g_ent[1],"evade/side",SH_AI_TF_FLIGHT_LINE,0,0,0,&idx)==1);
    CHECK(sh_ai_anim_valid_run(&g_fake,&g_ent[1],"evade/side",SH_AI_TF_FLIGHT_LINE,1,0,0,&idx)==0);
    CHECK(sh_ai_anim_valid_run(&g_fake,&g_ent[1],"evade/side",0,1,0,0,&idx)==1);
    CHECK(sh_ai_anim_valid_run(&g_fake,&g_ent[1],"evade/still",0,0,0,0,&idx)==0);
    g_ent[1].flies = 0; g_ent[1].origin[2] = 0;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == 1 && idx == 0);
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_ANIM_DELTA, 1, 0, 0, &idx) == 1 && idx == 1);
    /* with a seed every animation is still tried, in an order the seed shuffles: both steps come first by turns */
    {
        int seen[2] = { 0, 0 };
        unsigned sd;
        for (sd = 1; sd <= 40; sd++) {
            CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_ANIM_DELTA, -1, sd, 0, &idx) == 1);
            if (idx == 0 || idx == 1) seen[idx]++;
        }
        CHECK(seen[0] > 0 && seen[1] > 0 && seen[0] + seen[1] == 40);
        /* each node's path queries take keys of their own; the same node and animation the same key */
        CHECK(sh_ai_anim_key(1000, "evades/lr_small", 0) != sh_ai_anim_key(1000, "evades/lr_medium", 0));
        CHECK(sh_ai_anim_key(1000, "evades/lr_small", 1) == sh_ai_anim_key(1000, "evades/lr_small", 1));
        CHECK(sh_ai_anim_key(1000, "evades/lr_small", 1) - sh_ai_anim_key(1000, "evades/lr_small", 0) == 1);
        CHECK(sh_ai_anim_key(1000, "x", 63) < 1000 + SH_AI_KEY_SPAN);
    }
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/still", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == 0);
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/none", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == -1);
    /* the enemy's view centre: a side step out of a straight line keeps 18 degrees: refused at 20 */
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_AVOID_ENEMY_FOV, -1, 0, 0, &idx) == 0);
    /* the eyes from the end point: a wall between the step and the enemy */
    g_wall_x = 300;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_EYE_VISIBILITY, -1, 0, 0, &idx) == 0);
    g_wall_x = 0;
    /* a path still being searched answers 2, then the step fits */
    g_ent[1].path_ready = 1; g_ent[1].path_calls = 0;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_NAV_DIRECT, 0, 0, 0, &idx) == 2);
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_NAV_DIRECT, 0, 0, 0, &idx) == 1);
    /* no ground where the step ends */
    g_hole_x = -1;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "evade/side", SH_AI_TF_NAV_ENDPOINT, -1, 0, 0, &idx) == 0);
    /* VALIDATE_ANIM_DELTA is DOOM Eternal's navigation trace: a swipe with no root motion fits wherever the demon
     * stands (no floor test, no line), even where the floor probe of its end would find nothing */
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "melee/swipe", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == 1 && idx == 0);
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "melee/swipe", SH_AI_TF_NAV_ENDPOINT, -1, 0, 0, &idx) == 0);
    g_hole_x = 0;
    /* a player or a demon in the way stops the plain bounds test, never the navigation trace; the world does */
    g_actor_x = 150;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "melee/lunge", SH_AI_TF_BOUNDS, -1, 0, 0, &idx) == 0);
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "melee/lunge", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == 1);
    g_actor_x = 0;
    g_wall_x = 150;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "melee/lunge", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == 0);
    g_wall_x = 0;
    /* a lunge whose end has no floor */
    g_hole_x = 200;
    CHECK(sh_ai_anim_valid_run(&g_fake, &g_ent[1], "melee/lunge", SH_AI_TF_ANIM_DELTA, -1, 0, 0, &idx) == 0);
    g_hole_x = 0;

    /* firing_position: the current place (600 from the target, ideal 600, seeing it) is kept for "any";
     * "new" moves; "superior" finds nothing better; a wall at x 300 makes every place on the near side blind */
    memset(&q, 0, sizeof q);
    q.target = &g_ent[2];
    q.min = 300; q.max = 900; q.ideal = 600; q.visible = 1; q.count = 8; q.path_weight = 0.5f;
    q.kind = SH_AI_POS_ANY;
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 0 && out[0] == 0 && out[1] == 0);
    q.kind = SH_AI_POS_NEW;
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 0 && (out[0] != 0 || out[1] != 0));
    q.kind = SH_AI_POS_SUPERIOR;
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 2);
    g_wall_x = 300;   /* the demon is blind: any place that sees over the wall is superior */
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 0 && out[0] > 300);
    q.kind = SH_AI_POS_REPOSITION;
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 0 && out[0] > 600);   /* the far half */
    q.count = 500;                                        /* a ring of 500 candidates */
    g_ent[1].path_calls = 0;
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 0 && out[0] > 599.9f);
    CHECK(g_ent[1].path_calls > 16);                      /* every candidate past 16 is asked */
    q.count = 8;
    g_wall_x = 0;
    g_ent[1].path_none = 1;
    q.kind = SH_AI_POS_NEW;
    CHECK(sh_ai_firing_run(&g_fake, &g_ent[1], &q, 0, out) == 2);
    g_ent[1].path_none = 0;

    /* spline_clear: open ground is clear, with the points on it; a wall or a hole is not */
    memset(&sq, 0, sizeof sq);
    sq.target = &g_ent[2];
    memcpy(sq.to, g_ent[2].origin, 12);
    sq.table.t = st_t; sq.table.v = st_v;
    sq.table.n = 2; sq.table.t[0] = 0.5f; sq.table.v[0] = 0.25f; sq.table.t[1] = 1.0f; sq.table.v[1] = 0;
    sq.roll = -90; sq.nav_ground = 1;
    CHECK(sh_ai_spline_run(&g_fake, &g_ent[1], &sq, pts, 20, &n) == 1 && n == 3);
    CHECK(fabsf(pts[1][0] - 300) < 1e-3f && fabsf(pts[1][1] + 150) < 1e-3f);   /* 0.25 x 600 to the right */
    g_wall_x = 250;
    CHECK(sh_ai_spline_run(&g_fake, &g_ent[1], &sq, pts, 20, &n) == 0);
    g_wall_x = 0;
    g_hole_x = 200;
    CHECK(sh_ai_spline_run(&g_fake, &g_ent[1], &sq, pts, 20, &n) == 0);
    sq.nav_ground = 0;
    CHECK(sh_ai_spline_run(&g_fake, &g_ent[1], &sq, pts, 20, &n) == 1);   /* without TF_NAV_GROUND the hole is fine */
    g_hole_x = 0;
}

/* can_see and find_position against an occluder: the trace path they use
 * (the sight primitive from the eye) answers false behind a wall even while
 * the perception says it has seen the player. */
static void test_sight_against_a_wall(void)
{
    const char *log;
    printf("-- can_see and find_position against a wall\n");
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  print('see ' .. tostring(self:can_see(ent(2))))\n"
        "  local p, why = self:find_position({ target = ent(2), min = 100, max = 300, ideal = 200, count = 8 })\n"
        "  print('pos ' .. (p and string.format('%.0f %.0f', p.x, p.y) or why))\n"
        "  local q = self:find_position({ target = ent(2), ideal = 200, min = 100, max = 300, count = 8, visible = false })\n"
        "  print('blind ' .. tostring(q ~= nil))\n"
        "end)\n"));
    g_ent[1].visible = 1;
    g_ent[2].origin[0] = 600; g_ent[2].origin[1] = 0;
    tick();                                  /* open room: seen, a place found */
    g_wall_x = 300; g_wall_top = 1000;
    tick();                                  /* a wall between them, perception still remembers */
    g_ent[1].visible = 0; g_wall_x = 0;
    tick();                                  /* no wall, perception has not seen it: not seen */
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "see true\npos ") != NULL);
    CHECK(strstr(log, "see false\npos ") != NULL);
    /* with the wall, only the places beyond it (x > 300) see the player */
    {
        const char *second = strstr(log, "see false\npos ");
        float x = 0, y = 0;
        CHECK(second && sscanf(second + 14, "%f %f", &x, &y) == 2 && x > 300);
    }
    CHECK(strstr(log, "blind true") != NULL);
    sh_script_map_end();
}

static void test_brain_calls(void)
{
    const char *log;
    printf("-- the brain's calls through scripts\n");
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then\n"
        "    self:recoil(0.2)\n"
        "    print('use ' .. tostring(self:weapon_use('recoil:')) .. ' ' .. tostring(self:weapon_use('other')))\n"
        "    print('ready ' .. tostring(self:weapon_ready()))\n"
        "    self:aim_point({x = 1, y = 2, z = 3})\n"
        "    print('valid ' .. tostring(self:animation_fits('evade/side', {tests='TF_NAV_ENDPOINT TF_BOUNDS', side=1})))\n"
        "    print('valid2 ' .. tostring(self:animation_fits('evade/side')))\n"
        "    print('valid3 ' .. tostring(self:animation_fits('evade/still', {tests='VALIDATE_ANIM_DELTA'})))\n"
        "    print('valid4 ' .. table.concat({tostring(select(1, self:animation_fits('evade/none'))), select(2, self:animation_fits('evade/none'))}, ' '))\n"
        "    local p, why = self:path_points({x = 30, y = 40, z = 0}, true)\n"
        "    print('pts ' .. tostring(p) .. ' ' .. tostring(why))\n"
        "    print('mt ' .. tostring(ent(4):monster_type()) .. ' ' .. tostring(ent(3):monster_type()) .. ' ' .. tostring(self:monster_type()))\n"
        "    self:pain_string('combo')\n"
        "    self:block_pain('PAIN_PUSHBACK', 7)\n"
        "    print('pain ' .. tostring(self:request_pain('PAIN_FALTER', 800, 17)) .. ' ' .. table.concat({tostring(select(1, self:request_pain('falter_light'))), select(2, self:request_pain('falter_light'))}, ' '))\n"
        "  else\n"
        "    local p, length = self:path_points({x = 30, y = 40, z = 0}, true)\n"
        "    print('pts2 ' .. #p .. ' ' .. p[2].x .. ' ' .. p[3].y .. ' ' .. length)\n"
        "    local f, why = self:firing_position({ target = ent(2), kind = 'new', min = 50, max = 400, ideal = 200, visible = true, parms = {} })\n"
        "    print('fp ' .. tostring(f ~= nil) .. ' ' .. tostring(why))\n"
        "    local g = self:firing_position({ kind = 'superior', min = 50, max = 400, ideal = 141 })\n"
        "    print('fp2 ' .. tostring(g) .. ' ' .. tostring(select(2, self:firing_position({ kind = 'superior', min = 50, max = 400, ideal = 141 }))))\n"
        "    local ok, pts = self:spline_clear(ent(2), { times = {0.5, 1}, values = {0.25}, roll = { value = 90 } }, 1, 'TF_NAV_GROUND')\n"
        "    print('spline ' .. tostring(ok) .. ' ' .. #pts .. string.format(' %.0f %.0f', pts[3].x, pts[3].y))\n"
        "    local ok2 = self:spline_clear(ent(2), { table = { times = { ['times[1]'] = 0.5, ['times[2]'] = 1 }, values = { ['values[1]'] = 0.1 } } }, 0)\n"
        "    print('spline2 ' .. tostring(ok2))\n"
        "    local ok3, p3 = self:spline_clear(ent(2), { table = { {t = 0, v = 0}, {t = 0.5, v = 0.25}, {t = 1, v = 0} }, roll = -90 }, 0)\n"
        "    print(string.format('spline3 %s %d %.0f', tostring(ok3), #p3, p3[2].y))\n"
        "    local knots = {} for i = 1, 60 do knots[i] = {t = i / 61, v = 0.05} end\n"
        "    local ok4, p4 = self:spline_clear(ent(2), { table = knots, roll = 90 }, 0)\n"
        "    local ts, vs = {}, {} for i = 1, 30 do ts[i] = i / 31; vs[i] = 0.02 end ts[31] = 1\n"
        "    local ok5, p5 = self:spline_clear(ent(2), { times = ts, values = vs }, 0)\n"
        "    print('long splines ' .. tostring(ok4) .. ' ' .. #p4 .. ' ' .. tostring(ok5) .. ' ' .. #p5)\n"
        "    local many = self:find_position({ target = ent(2), min = 100, max = 70000, ideal = 200, count = 64, visible = false })\n"
        "    print('many ' .. tostring(many ~= nil))\n"
        "    self:pain_string(nil)\n"
        "    self:aim_point(nil)\n"
        "    print('ready2 ' .. tostring(self:weapon_ready()))\n"
        "  end\n"
        "end)\n"));
    g_ent[1].ready = 1;
    g_ent[1].path_ready = 1;
    g_ent[4].monster = 65536;
    tick();
    g_ent[1].enemy = 2;
    g_ent[1].ready = 0;
    g_ent[2].vel[0] = 10;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(fabsf(g_ent[1].recoil - 0.2f) < 1e-6f);
    CHECK(strstr(log, "use true false\n") != NULL && !strcmp(g_ent[1].weapon_use, "recoil:"));
    CHECK(strstr(log, "ready true\n") != NULL && strstr(log, "ready2 false\n") != NULL);
    CHECK(g_ent[1].aimed && g_ent[1].aim[0] == 1 && g_ent[1].aim[2] == 3);
    CHECK(strstr(log, "valid true\nvalid2 true\nvalid3 false\nvalid4 nil no such node\n") != NULL);
    CHECK(strstr(log, "pts nil searching\n") != NULL);
    CHECK(strstr(log, "mt AI_MONSTER_BARON nil AI_MONSTER_NONE\n") != NULL);
    CHECK(strstr(log, "pain true false the pain graph has no clip for it\n") != NULL);
    CHECK(g_ent[1].block_reaction == 7 && g_ent[1].block_ms == 7000);    /* PAIN_PUSHBACK */
    CHECK(g_ent[1].pain_asked == 3 && g_ent[1].pain_damage == 0.0f);   /* the last ask: PAIN_FALTER_LIGHT, no damage */
    CHECK(g_ent[1].falter_joint == 17 && g_ent[1].pain_joint == -1);
    CHECK(!strcmp(g_ent[1].pain, "(engine)"));                            /* combo, then nil */
    CHECK(strstr(log, "pts2 3 30.0 40.0 70.0\n") != NULL);
    CHECK(strstr(log, "fp true nil\n") != NULL);
    CHECK(strstr(log, "fp2 nil none\n") != NULL);
    CHECK(strstr(log, "spline3 true 3 ") != NULL);   /* the knot at 0.5 is inside: three points */
    CHECK(strstr(log, "spline true 3 110 100\n") != NULL);                  /* the player one second ahead */
    CHECK(strstr(log, "spline2 true\n") != NULL);
    CHECK(strstr(log, "long splines true 62 true 32\n") != NULL);   /* never cut: every knot inside is a point */
    CHECK(strstr(log, "many true\n") != NULL);                      /* 64 candidates, a max above 65,536 */
    CHECK(strstr(g_events, "1:clearAimFocus()\n") != NULL);
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    if (g_fail) printf("brain log:\n%s", log);
    sh_script_map_end();
}

/* trigger, trigger_pulled, weapon_ready and equip act on the weapon in the hand a script names, else the demon's weapon
 * hand; equip takes the item by its decl, says where it went, and warns once when the game would never fire it. */
static void test_weapon_hands(void)
{
    const char *log;
    printf("-- the weapon calls agree on the hand and the item\n");
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then\n"
        "    print('hand ' .. tostring(select(2,self:equip('weapon/ai/brute/cannon'))))\n"
        "    print('hand2 ' .. tostring(select(2,self:equip('weapon/ai/brute/cannon'))))\n"
        "    print('hand3 ' .. tostring(select(2,self:equip(0))))\n"
        "    print('held ' .. tostring(self:held()) .. ' ' .. tostring(self:held('left')))\n"
        "    self:trigger(true)\n"
        "    print('pulled ' .. tostring(self:trigger_pulled()))\n"
        "    self:trigger(true, 'left')\n"
        "    print('ready ' .. tostring(self:weapon_ready('left')))\n"
        "    self:trigger(false, 'right')\n"
        "    print('full ' .. tostring(select(2,self:equip('mods/aaaaaaaa/weapon/ai/brute/claw'))))\n"
        "  elseif step == 2 then\n"
        "    self:trigger(true)\n"
        "    print('pulled2 ' .. tostring(self:trigger_pulled()))\n"
        "    print(pcall(self.equip, self, 'weapon/none'))\n"
        "    print(pcall(self.equip, self, 9))\n"
        "    print(pcall(self.trigger, self, true, 'third'))\n"
        "    print(pcall(self.equip, self, -1))\n"
        "  end\n"
        "end)\n"));
    g_ent[1].nitems = 2;   /* this test carries two */
    g_ent[1].held = "mods/aaaaaaaa/weapon/ai/brute/claw";
    g_ent[1].item[0] = "mods/aaaaaaaa/weapon/ai/brute/claw";
    g_ent[1].item_hand[0] = SH_AI_HAND_RIGHT;
    g_ent[1].item[1] = "mods/aaaaaaaa/weapon/ai/brute/cannon";
    g_ent[1].item_hand[1] = SH_AI_HAND_LEFT;
    g_ent[1].trigger = 1;
    g_ent[1].ready = 1;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "hand left\nhand2 left\nhand3 right\n") != NULL);
    /* the held item is the engine's answer, the mod's own name without its prefix */
    CHECK(strstr(log, "held weapon/ai/brute/claw weapon/ai/brute/claw\n") != NULL);
    /* the right hand is the weapon hand: the cannon in the left one is never fired, said once */
    CHECK(strstr(log, "weapon/ai/brute/cannon goes in the demon's left hand") != NULL);
    CHECK(strstr(log, "set weaponSlot = \"EQUIP_LEFT_HAND\"") != NULL);
    CHECK(strstr(strstr(log, "goes in the demon's left hand") + 1, "goes in the demon's left hand") == NULL);
    CHECK(strstr(g_events, "1:equipInventoryItemByIndex(1)\n1:equipInventoryItemByIndex(1)\n"
                           "1:equipInventoryItemByIndex(0)\n1:pullTriggerRight()\n") != NULL);
    CHECK(strstr(log, "pulled true\n") != NULL);
    CHECK(strstr(g_events, "1:pullTriggerLeft()\n1:releaseTriggerRight()\n") != NULL);
    CHECK(strstr(log, "ready true\n") != NULL && g_ent[1].asked_hand == SH_AI_HAND_LEFT);
    CHECK(strstr(log, "full right\n") != NULL);
    /* a demon whose behaviour fires from the left hand: no hand named means the left one */
    g_ent[1].weapon_hand = SH_AI_HAND_LEFT;
    g_events[0] = 0;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(g_events, "1:pullTriggerLeft()\n") != NULL && g_ent[1].asked_hand == SH_AI_HAND_LEFT);
    CHECK(strstr(log, "pulled2 true\n") != NULL);
    CHECK(strstr(log, "this demon carries no \"weapon/none\" (it carries: weapon/ai/brute/claw, "
                      "weapon/ai/brute/cannon)") != NULL);
    CHECK(strstr(log, "this demon has no inventory item 9") != NULL);
    CHECK(strstr(log, "\"trigger\" needs the hand as \"left\" or \"right\"") != NULL);
    CHECK(strstr(log, "\"equip\" needs an inventory index of 0 or more, got -1") != NULL);
    sh_script_map_end();
}

/* face: exact by default; { travel = inches } becomes the move's tolerance,
 * the radius the engine's turn-clip query lets a clip's root step. */
static void test_face_travel(void)
{
    printf("-- face with turn clips that travel\n");
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  self:face({x = 0, y = 100, z = 0})\n"
        "  self:face({x = 0, y = 100, z = 0}, { travel = 40 })\n"
        "  self:face(ent(2), { travel = 30 })\n"
        "  self:face(ent(2))\n"
        "  print(pcall(self.face, self, ent(2), { speed = 3 }))\n"
        "  print(pcall(self.face, self, ent(2), { travel = -1 }))\n"
        "end)\n"));
    tick();
    CHECK(strstr(g_events, "1:ssaction_MoveToPoint(0 0 0,2,0.1,1,0 1 0)\n"
                           "1:ssaction_MoveToPoint(0 0 0,2,40,1,0 1 0)\n"
                           "1:ssaction_MoveToPoint(0 0 0,2,30,1,0.707107 0.707107 0)\n"
                           "1:setFocus(e2,0,1,") != NULL);
    CHECK(strstr(log_of("aaaaaaaa"), "\"face\" knows the option travel, not \"speed\"") != NULL);
    CHECK(strstr(g_log, "\"face\" needs travel as a distance in inches, 0 or more") != NULL);
    sh_script_map_end();
}

/* path_points answers every point of a long engine path. */
static void test_shared_path_reads(void)
{
    CHECK(start(
        "api = 1\n"
        "local n = 0\n"
        "on.think('ai/brute', function(e)\n"
        "  n = n+1\n"
        "  local a,b={x=10,y=0,z=0},{x=40,y=0,z=0}\n"
        "  local x,y = a,b; if n%2 == 0 then x,y=b,a end\n"
        "  local p,l=e:path_points(x,true); local other,m=e:path_points(y,true)\n"
        "  local ep,el=e:path_points(ent(2),true)\n"
        "  local copy,again=e:path_points(x,true)\n"
        "  local len,why=e:path_length(b); local reachable=e:can_reach(b)\n"
        "  if n==1 or n==3 then\n"
        "    assert(not p and not other and not ep and not copy and not len and reachable==nil)\n"
        "    assert(l=='searching' and m==l and el==l and again==l and why==l)\n"
        "  elseif n==2 then\n"
        "    assert(l==40 and m==10 and again==l and len==40 and reachable==true)\n"
        "    assert(ep[#ep].x==100 and el==200)\n"
        "    p[#p].x=-1; assert(copy[#copy].x==40)\n"
        "  else\n"
        "    assert(not p and l=='no path' and again==l and why==l and reachable==false)\n"
        "  end\n"
        "  print('path update '..n)\n"
        "end)\n"));
    memset(path_jobs, 0, sizeof path_jobs);
    path_job_count = path_polls = 0;
    consuming_paths = 1;
    tick();
    g_ent[2].origin[0] = 150;   /* The in-flight read belongs to that moving entity. */
    tick();
    tick();
    g_ent[1].path_none = 1;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "path update 4\n"));
    CHECK(path_job_count == 4 && path_polls == 16);
    consuming_paths = 0;
    sh_script_map_end();
}

static void test_long_path(void)
{
    const char *log;
    printf("-- path_points answers a long path whole\n");
    CHECK(start("api = 1\n"
                "on.think('ai/brute', function(self)\n"
                "  local p = self:path_points({x = 30, y = 40, z = 0})\n"
                "  print('long path ' .. #p .. ' ' .. p[300].x)\n"
                "end)\n"));
    g_ent[1].path_long = 300;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "long path 300 299.0\n") != NULL);
    g_ent[1].path_long = 0;
    sh_script_map_end();
}

/* The engine's fire control through scripts: what each call sends and reads. */
static void test_fire_calls(void)
{
    const char *log;
    printf("-- the fire control calls send the engine's events and read its state\n");
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  print('mode0 ' .. table.concat({select(2,self:fire_mode())}, ' '))\n"
        "  print('set ' .. tostring(self:fire_mode('FIREWHENREADY')))\n"
        "  print('mode1 ' .. table.concat({select(2,self:fire_mode())}, ' '))\n"
        "  self:fire_mode('aifiremode_sprayWhenReady')\n"
        "  self:fire_mode(0)\n"
        "  print('mode2 ' .. table.concat({select(2,self:fire_mode())}, ' '))\n"
        "  print('pull ' .. tostring(self:pull_trigger()))\n"
        "  print('pulled ' .. tostring(self:trigger_pulled()))\n"
        "  self:release_trigger()\n"
        "  print('released ' .. tostring(self:trigger_pulled()))\n"
        "  print('gated ' .. tostring(self:pull_trigger(true)))\n"
        "  print('gated left ' .. tostring(self:pull_trigger(true, 'left')))\n"
        "  self:release_trigger('left')\n"
        "  print('plain left ' .. tostring(self:pull_trigger(false, 'left')))\n"
        "  local on, info = self:muzzle_on_target()\n"
        "  print(('muzzle %s %s %s %.1f %s %s %s %s'):format(tostring(on), tostring(info.focus_valid),\n"
        "    info.point.x, info.radius, info.precision, tostring(info.require_muzzle), tostring(info.tracking),\n"
        "    tostring(info.body_rotation)))\n"
        "  print('firing ' .. tostring(self:muzzle_on_target('firing', 'left')))\n"
        "  self:focus(ent(2))\n"
        "  self:focus(ent(2), 'best')\n"
        "  self:focus(ent(2), 'AIMPOINT_HEAD')\n"
        "  self:focus({x = 1, y = 2, z = 3})\n"
        "  self:focus(nil)\n"
        "  print('hold ' .. tostring(self:hold()))\n"
        "  print('hold2 ' .. tostring(self:hold('RELAXED')))\n"
        "  print('hold3 ' .. table.concat({tostring(self:hold('AIIDLETURN_INCOVER'))}, ' '))\n"
        "  local h4, why4 = self:hold('incover')\n"
        "  print('hold4 ' .. tostring(h4) .. ' | ' .. tostring(why4))\n"
        "  print('track ' .. tostring(self:tracking()) .. ' ' .. tostring(self:body_rotation()))\n"
        "  print('set tracking ' .. tostring(self:tracking(false)) .. ' ' .. tostring(self:body_rotation(true)))\n"
        "  print('track2 ' .. tostring(self:tracking()) .. ' ' .. tostring(self:body_rotation()))\n"
        "end)\n"));
    g_ent[1].sim = 1;
    g_ent[1].ready = 1;
    g_ent[1].gate = 0;
    g_ent[1].focus_valid = 1;
    g_ent[1].focus_point[0] = 12; g_ent[1].focus_point[1] = 3; g_ent[1].focus_point[2] = 4;
    g_ent[1].focus_radius = 24.5f;
    g_ent[1].precision = 1;
    g_ent[1].require = 1;
    g_ent[1].tracking = 1;
    g_ent[1].body_rot = 1;
    g_ent[1].muzzle = 1;
    g_ent[1].no_turn_entry = 1u << SH_AI_IDLETURN_INCOVER;
    tick();
    log = log_of("aaaaaaaa");
    if (g_fail) printf("fire log:\n%s\nevents:\n%s", log, g_events);
    if (sh_script_status("aaaaaaaa") != SH_SCRIPT_RUNNING) printf("stop: %s\nlog:\n%s\n", stop_of("aaaaaaaa"), log);
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    /* the fire mode: read, set by the engine's event, read back (the animation event's mode apart) */
    CHECK(strstr(log, "mode0 AIFIREMODE_HOLDFIRE AIFIREMODE_HOLDFIRE\n") != NULL);
    CHECK(strstr(log, "set true\n") != NULL);
    CHECK(strstr(log, "mode1 AIFIREMODE_FIREWHENREADY AIFIREMODE_HOLDFIRE\n") != NULL);
    CHECK(strstr(log, "mode2 AIFIREMODE_HOLDFIRE AIFIREMODE_HOLDFIRE\n") != NULL);
    CHECK(strstr(g_events, "park\n1:ssaction") == NULL);   /* the park comes first, once */
    CHECK(strstr(g_events, "1:setFireMode(3)\n1:setFireMode(4)\n1:setFireMode(0)\n"
                           "1:ae_aIPullTrigger(noanim,right_hand,0)\n1:releaseTriggerRight()\n") != NULL);
    /* the trigger: the engine's own state is read back after each order */
    CHECK(strstr(log, "pull true\npulled true\nreleased false\n") != NULL);
    CHECK(strstr(g_events, "1:ae_aIPullTrigger(noanim,right_hand,1)\n"
                           "1:ae_aIPullTrigger(noanim,left_hand,1)\n1:releaseTriggerLeft()\n"
                           "1:ae_aIPullTrigger(noanim,left_hand,0)\n") != NULL);
    CHECK(strstr(log, "gated false\ngated left false\nplain left true\n") != NULL);
    /* the muzzle test: the engine's answer and the inputs it read */
    CHECK(strstr(log, "muzzle true true 12.0 24.5 PRECISE true true true\n") != NULL);
    CHECK(g_ent[1].muzzle_mode == SH_AI_MUZZLE_FIRING && g_ent[1].muzzle_hand == SH_AI_HAND_LEFT);
    CHECK(strstr(log, "firing true\n") != NULL);
    /* the focus: an entity, a point, nothing */
    CHECK(strstr(g_events, "1:setFocus(e2,1,1,3)\n1:setFocus(e2,1,1,10)\n1:setFocus(e2,1,1,1)\n") != NULL);
    CHECK(g_ent[1].aimed && g_ent[1].aim[0] == 1 && g_ent[1].aim[1] == 2 && g_ent[1].aim[2] == 3);
    CHECK(strstr(g_events, "1:clearAimFocus()\n") != NULL);
    /* hold: the engine's ClearMove, then its idle with the turn type; the default is COMBAT */
    CHECK(strstr(g_events, "clear_move\n1:ssaction_Idle(-1,1)\nclear_move\n1:ssaction_Idle(-1,0)\n"
                           "clear_move\n1:ssaction_Idle(-1,2)\nclear_move\n1:ssaction_Idle(-1,2)\n") != NULL);
    CHECK(g_ent[1].clear_moves == 4);
    CHECK(strstr(log, "hold true\nhold2 true\n") != NULL && strstr(log, "hold3 false\n") != NULL);
    CHECK(strstr(log, "hold4 false | the demon's aibehavior decl has no turnParms entry for that turn\n") != NULL);
    CHECK(strstr(log, "\"hold\": the demon's aibehavior decl has no turnParms entry for AIIDLETURN_INCOVER, so the "
                      "game stands it still but never turns it in place; add one (turnParms item[2]) for it to "
                      "turn.") != NULL);
    CHECK(strstr(log, "no turnParms entry for AIIDLETURN_INCOVER") != NULL &&
          strstr(strstr(log, "no turnParms entry for AIIDLETURN_INCOVER") + 1, "no turnParms entry for AIIDLETURN_INCOVER") == NULL);   /* said once */
    /* the two switches */
    CHECK(strstr(log, "track true true\nset tracking true true\ntrack2 false true\n") != NULL);
    CHECK(strstr(g_events, "1:enableHeadTracking(0)\n1:enableBodyRotation(1)\n") != NULL);
    /* hold clears the script's record of its move */
    sh_script_map_end();

    /* body rotation off: the engine will not turn the demon; hold says so */
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  print('hold ' .. table.concat({tostring(self:hold())}, ' '))\n"
        "  local a, b = self:hold('COMBAT')\n"
        "  print('why ' .. tostring(a) .. ' ' .. tostring(b))\n"
        "end)\n"));
    g_ent[1].body_rot = 0;
    g_ent[1].focus_valid = 1;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "why false body rotation is off\n") != NULL);
    sh_script_map_end();

    /* a hold ends a move the script waits on */
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:face({x = 500, y = 0, z = 0}) end\n"
        "  if step == 2 then self:hold() end\n"
        "  local d = self:move_done()\n"
        "  print('d ' .. step .. ' ' .. tostring(d) .. ' ' .. tostring(self:turn_done()))\n"
        "end)\n"));
    g_ent[1].move_status = 3;
    g_ent[1].yaw = 90;   /* facing away from the face target until the hold */
    tick(); tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "d 1 false false\nd 2 true true\n") != NULL);
    sh_script_map_end();
}

/* A hand that is no hand, a muzzle test the session lacks, and the fire calls
 * with no engine function behind them: each answers with one plain sentence. */
static void test_fire_refusals(void)
{
    const char *log;
    printf("-- the fire control calls refuse plainly\n");
    expect_stop("self:fire_mode('BURST')", "\"fire_mode\" does not know the fire mode \"BURST\" (the game's AIFIREMODE_ "
                "names: HOLDFIRE, WEAPON_EXPLICIT_RELEASE, WEAPON, FIREWHENREADY, SPRAYWHENREADY)");
    expect_stop("self:fire_mode('AIFIREMODE_MAX')", "\"fire_mode\" does not know the fire mode \"AIFIREMODE_MAX\"");
    expect_stop("self:fire_mode(9)", "\"fire_mode\" needs a fire mode from 0 (HOLDFIRE) to 4 (SPRAYWHENREADY), got 9");
    expect_stop("self:fire_mode(true)", "\"fire_mode\" needs a fire mode name such as \"FIREWHENREADY\", got boolean");
    expect_stop("ent(3):fire_mode('HOLDFIRE')", "\"fire_mode\" works only on a demon, and this entity is not one");
    expect_stop("self:pull_trigger('yes')", "\"pull_trigger\" needs true or false for whether the game's fire check must "
                "pass first, got string");
    expect_stop("self:pull_trigger(true, 'third')", "\"pull_trigger\" needs the hand as \"left\" or \"right\"");
    expect_stop("self:release_trigger('third')", "\"release_trigger\" needs the hand as \"left\" or \"right\"");
    expect_stop("self:muzzle_on_target('hard')", "\"muzzle_on_target\" needs the test as \"pull\", \"firing\" or \"plain\", "
                "got hard");
    expect_stop("self:muzzle_on_target(5)", "\"muzzle_on_target\" needs the test as \"pull\", \"firing\" or \"plain\", got number");
    expect_stop("self:focus(5)", "\"focus\" needs an entity, a position or nil, got number");
    expect_stop("self:focus(ent(2), 'NECK')", "\"focus\" does not know the aim point \"NECK\"");
    expect_stop("self:focus(ent(2), 3)", "\"focus\" needs an aim point name, as \"BEST\", got number");
    expect_stop("self:focus({x = 1, y = 'a', z = 3})", "\"focus\" needs a position with a number for y");
    expect_stop("self:hold('SPRINT')", "\"hold\" needs the turn as \"RELAXED\", \"COMBAT\" or \"INCOVER\" (the game's "
                "AIIDLETURN_ names), got SPRINT");
    expect_stop("self:hold(1)", "\"hold\" needs the turn as \"RELAXED\", \"COMBAT\" or \"INCOVER\" (the game's "
                "AIIDLETURN_ names), got number");
    expect_stop("self:tracking('on')", "\"tracking\" needs true or false, got string");
    expect_stop("self:body_rotation(1)", "\"body_rotation\" needs true or false, got number");

    /* a demon whose weapon hand is not a hand */
    CHECK(start("api = 1\non.think('ai/brute', function(self) self:pull_trigger() end)\n"));
    g_ent[1].weapon_hand = 7;
    tick();
    CHECK(strstr(stop_of("aaaaaaaa"), "\"pull_trigger\": this demon's weapon hand (weaponSlot in its aibehavior decl) "
                                      "is not a hand; name the hand, \"left\" or \"right\"") != NULL);
    sh_script_map_end();
    CHECK(start("api = 1\non.think('ai/brute', function(self) self:release_trigger() end)\n"));
    g_ent[1].weapon_hand = 7;
    tick();
    CHECK(strstr(stop_of("aaaaaaaa"), "\"release_trigger\": this demon's weapon hand") != NULL);
    sh_script_map_end();

    /* an engine without the game parts: the reads refuse, the hold still stands the demon, and the muzzle
     * test answers nil beside the inputs it could read */
    {
        sh_script_ai_engine bare = g_fake;
        bare.fire_modes = NULL; bare.focus_state = NULL; bare.muzzle_test = NULL; bare.clear_move = NULL;
        bare.idle_turn_entry = NULL;
        sh_script_ai_set_engine(&bare);
        expect_stop("self:fire_mode()", "\"fire_mode\" is not available in this session (Snapmap+ could not find the game "
                    "function it needs; see the backend log)");
        expect_stop("self:muzzle_on_target()", "\"muzzle_on_target\" is not available in this session");
        expect_stop("self:tracking()", "\"tracking\" is not available in this session");
        expect_stop("self:body_rotation()", "\"body_rotation\" is not available in this session");
        CHECK(start("api = 1\non.think('ai/brute', function(self) print('hold ' .. tostring(self:hold())) end)\n"));
        tick();
        CHECK(strstr(log_of("aaaaaaaa"), "hold true\n") != NULL);   /* nothing to say it will not turn */
        CHECK(strstr(g_events, "1:ssaction_Idle(-1,1)\n") != NULL && strstr(g_events, "clear_move") == NULL);
        sh_script_map_end();
        bare = g_fake;
        bare.muzzle_test = NULL;
        sh_script_ai_set_engine(&bare);
        CHECK(start("api = 1\non.think('ai/brute', function(self) local on, i = self:muzzle_on_target() "
                    "print('muzzle ' .. tostring(on) .. ' ' .. tostring(i.focus_valid)) end)\n"));
        g_ent[1].focus_valid = 1;
        tick();
        log = log_of("aaaaaaaa");
        CHECK(strstr(log, "muzzle nil true\n") != NULL);
        sh_script_map_end();
        sh_script_ai_set_engine(&g_fake);
    }
    /* the engine's muzzle answer unavailable for this weapon (no weapon in the hand): nil */
    CHECK(start("api = 1\non.think('ai/brute', function(self) print('muzzle ' .. tostring((self:muzzle_on_target()))) end)\n"));
    g_ent[1].muzzle = -1;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "muzzle nil\n") != NULL);
    sh_script_map_end();
}

/* This fixture registers only the AI part. Supply the state reads from
 * the separate body, animation, entity and perception parts. */
static int no_state(lua_State *L) { lua_pushnil(L); return 1; }
static int live_target(lua_State *L) { lua_pushboolean(L, 1); return 1; }
static int hostile_target(lua_State *L) { lua_pushliteral(L, "hostile"); lua_pushboolean(L, 1); return 2; }

/* The SDK's weapon library and the probe's fire line, on the same calls. */
static void test_enemy_weapon_sdk(void)
{
    const char *log;
    printf("-- enemy_weapon and the probe's fire line\n");
    CHECK(start(
        "api = 1\n"
        "local W = require('enemy_weapon')\n"
        "local probe = require('enemy_probe')\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then\n"
        "    print('equip ' .. tostring(W.equip(self, 'weapon/ai/brute/claw')))\n"
        "    W.fire_mode(self, 'FIREWHENREADY')\n"
        "    W.tick(self, 0.1)\n"
        "    W.tick(self, 0.1)\n"
        "    print('pull ' .. tostring(W.trigger(self, true, true)))\n"
        "    W.trigger(self, false)\n"
        "    print('ready ' .. tostring(W.ready(self)) .. ' pulled ' .. tostring(W.pulled(self)))\n"
        "    print('hold ' .. tostring(W.hold(self, 'COMBAT')))\n"
        "    local on, info = W.on_target(self, 'firing')\n"
        "    print('on ' .. tostring(on) .. ' ' .. tostring(info.focus_valid))\n"
        "    local st = W.state(self)\n"
        "    print('state ' .. st.mode .. ' ' .. st.anim_mode .. ' ' .. tostring(st.pulled) .. ' ' .. tostring(st.require_muzzle))\n"
        "    local w = probe.wrap({ projectile = function() end }, { print = print })\n"
        "    pcall(w.projectile, self, nil, 'rocket', {x = 0, y = 0, z = 0}, nil)\n"
        "    W.focus(self, {x = 5, y = 6, z = 7})\n"
        "  elseif step == 2 then\n"
        "    W.tick(self, 0.1)\n"
        "    W.focus(self, nil)\n"
        "    W.tick(self, 0.1)\n"
        "  end\n"
        "end)\n"));
    g_ent[1].sim = 1; g_ent[1].ready = 1; g_ent[1].gate = 1; g_ent[1].enemy = 2;
    g_ent[1].focus_valid = 1; g_ent[1].muzzle = 1; g_ent[1].require = 1; g_ent[1].focus_radius = 20.0f;
    g_ent[1].tracking = 1; g_ent[1].body_rot = 1;
    tick();
    g_ent[1].enemy = 3;
    tick();
    log = log_of("aaaaaaaa");
    if (g_fail) printf("sdk log:\n%s\nevents:\n%s\nstop: %s\n", log, g_events, stop_of("aaaaaaaa"));
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    CHECK(strstr(log, "equip right\n") != NULL);
    CHECK(strstr(log, "pull true\nready true pulled false\nhold true\non true true\n") != NULL);
    CHECK(strstr(log, "state AIFIREMODE_FIREWHENREADY AIFIREMODE_HOLDFIRE false true\n") != NULL);
    CHECK(strstr(log, "probe fire AIFIREMODE_FIREWHENREADY AIFIREMODE_HOLDFIRE pulled=false ready=true focus=true "
                      "muzzle=true radius=20.0 precision=NORMAL require=true\n") != NULL);
    /* the library asks the engine and keeps no fire state: the focus follows the enemy once per enemy, a fixed
     * point is left alone, and nil gives the enemy back */
    CHECK(strstr(g_events, "1:equipInventoryItemByIndex(0)\n1:setFireMode(3)\n1:setFocus(e2,1,1,3)\n"
                           "1:ae_aIPullTrigger(noanim,right_hand,1)\n1:releaseTriggerRight()\n"
                           "clear_move\n1:ssaction_Idle(-1,1)\n") != NULL);
    CHECK(strstr(g_events, "1:releaseTriggerRight()\nclear_move") != NULL);
    {
        const char *a = strstr(g_events, "1:setFocus(e2,1,1,3)\n");
        CHECK(a != NULL && strstr(a + 1, "1:setFocus(e2,1,1,3)\n") == NULL);
        CHECK(g_ent[1].aimed && g_ent[1].aim[0] == 5);   /* the fixed point went to the engine's aim-point call */
        CHECK(strstr(g_events, "1:clearAimFocus()\n1:setFocus(e3,1,1,3)\n") != NULL);   /* nil, then the enemy again */
    }
    sh_script_map_end();
}

static int allow_wound_observer(void) { return 1; }

static void test_wound_callback(void)
{
    int slot;
    sh_script_handle actor;
    sh_script_set_wound_observer(allow_wound_observer);
    CHECK(start("api = 1\non.wound('ai/brute', function(self, node) print('opened ' .. node) end)\n"));
    tick();
    slot = sh_script_wound_recipient(1, &actor);
    CHECK(slot >= 0 && actor);
    CHECK(sh_script_queue_post(slot, SH_SCRIPT_EV_WOUND, actor, 0, 0, 0, "Chest_Left", NULL) == 1);
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "opened Chest_Left\n") != NULL);
    sh_script_map_end();
    CHECK(sh_script_wound_recipient(1, &actor) == -1 && !actor);
    sh_script_set_wound_observer(NULL);
}

/* Lasers and rear footsteps use the mod's own joint tags and declaration names. */
static void test_lasers_and_rear_feet(void)
{
    const char *log;
    int owner, helper, stock, first, second, accepted, other_site;
    CHECK(sh_ai_set_wound_effect(&owner, 12, &first, 8));
    CHECK(sh_ai_set_wound_effect(&helper, 18, &first, 9));
    CHECK(sh_ai_wound_effect_at(&owner, 12, &first, 1, &accepted, &accepted) == 8);
    CHECK(sh_ai_wound_effect_at(&helper, 18, &first, 1, &accepted, &accepted) == 9);
    CHECK(sh_ai_wound_effect_at(&stock, 21, &first, 1, &accepted, &accepted) < 0);
    CHECK(sh_ai_wound_effect_at(&owner, 12, &second, 1, &accepted, &accepted) < 0);
    CHECK(sh_ai_wound_effect_at(&owner, 12, &first, 1, &other_site, &accepted) < 0);
    CHECK(sh_ai_wound_effect_at(&owner, 12, &first, 0, &accepted, &accepted) < 0);
    CHECK(sh_ai_wound_effect_at(&owner, 13, &first, 1, &accepted, &accepted) < 0);
    CHECK(sh_ai_wound_effect_at(&owner, 12, &first, 1, &accepted, &accepted) == 8);
    CHECK(sh_ai_set_wound_effect(&owner, 12, &first, 15));
    CHECK(sh_ai_wound_effect_at(&owner, 12, &first, 1, &accepted, &accepted) == 15);
    sh_ai_remove_wound_effects(12);
    CHECK(sh_ai_wound_effect_at(&owner, 12, &first, 1, &accepted, &accepted) < 0);
    CHECK(sh_ai_wound_effect_at(&helper, 18, &first, 1, &accepted, &accepted) == 9);
    sh_script_ai_reset();
    CHECK(sh_ai_wound_effect_at(&helper, 18, &first, 1, &accepted, &accepted) < 0);
    printf("-- wound_hides names the wound by its whole decl name and the meshes as written\n");
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  print('hides ' .. tostring(self:wound_hides('wounds/brute/chest', { 'body$2@chest', 'body$3@chest' })))\n"
        "  print('none ' .. tostring(self:wound_hides('wounds/brute/armor', {})))\n"
        "  assert(self:wound_effect('wounds/brute/chest', 'FX_CINEMATIC_4'))\n"
        "  assert(self:wound_disables_hit_group('wounds/brute/chest', 'armor'))\n"
        "  local ok, why = self:wound_disables_hit_group('wounds/missing', 'armor')\n"
        "  assert(not ok and why == 'the wound is not a loaded gorewounds declaration')\n"
        "  local ok, why = self:wound_effect('wounds/brute/armor', 'FX_UNKNOWN')\n"
        "  assert(not ok and why == 'the effect condition is unavailable')\n"
        "  local names = {}\n"
        "  for i = 1, 48 do names[i] = 'm' .. i end\n"
        "  print('all ' .. tostring(self:wound_hides('wounds/brute/chest', names)))\n"
        "end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "hides true\nnone true\nall true\n") != NULL);
    CHECK(strstr(g_events, " m46 m47 m48\n") != NULL);
    CHECK(strstr(g_events, "wound_effect 1 mods/aaaaaaaa/wounds/brute/chest FX_CINEMATIC_4\n") != NULL);
    CHECK(strstr(g_events, "disable_hit_group 1 mods/aaaaaaaa/wounds/brute/chest armor\n") != NULL);
    CHECK(strstr(g_events, "wound_hides mods/aaaaaaaa/wounds/brute/chest: body$2@chest body$3@chest\n"
                           "wound_hides mods/aaaaaaaa/wounds/brute/armor:\n") != NULL);
    sh_script_map_end();
    g_no_wound = 1;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  local ok, why = self:wound_hides('wounds/brute/chest', { 'a' })\n"
        "  print('hides ' .. tostring(ok) .. ' ' .. tostring(why))\n"
        "end)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "hides false the wound is not a loaded gorewounds decl\n") != NULL);
    sh_script_map_end();
    g_no_wound = 0; g_no_mesh = 1;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  local ok, why = self:wound_hides('wounds/brute/chest', { 'a' })\n"
        "  print('hides ' .. tostring(ok) .. ' ' .. tostring(why))\n"
        "end)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "hides false the demon's model has no mesh of one of these names\n") != NULL);
    sh_script_map_end();
    g_no_mesh = 0;
    expect_stop("self:wound_hides('w', 'mesh')", "\"wound_hides\" needs a list of mesh names here, got string");
    expect_stop("self:wound_hides('w', { 1 })", "\"wound_hides\" needs mesh names in its list, got number at 1");

    printf("-- laser_add, laser_remove and rear_footsteps ask the engine by tag and whole decl name\n");
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  print('add ' .. tostring(self:laser_add('laser_source_1')))\n"
        "  print('add2 ' .. tostring(self:laser_add('muzzlereference', 'ai/tyrant/main_beam')))\n"
        "  print('add3 ' .. tostring(self:laser_add('muzzlereference', native('revenant/laser1'))))\n"
        "  print('remove ' .. tostring(self:laser_remove('laser_source_1')))\n"
        "  print('feet ' .. tostring(self:rear_footsteps('impacteffect/footsteps/ai_tyrant', 'impacteffect/footsteps/ai_tyrant_metal')))\n"
        "end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "add true\nadd2 true\nadd3 true\nremove true\nfeet true\n") != NULL);
    CHECK(strstr(g_events, "laser_add laser_source_1 (decl)\n"
                           "laser_add muzzlereference mods/aaaaaaaa/ai/tyrant/main_beam\n"
                           "laser_add muzzlereference revenant/laser1\n"
                           "laser_remove laser_source_1\n"
                           "rear_footsteps mods/aaaaaaaa/impacteffect/footsteps/ai_tyrant -> "
                           "mods/aaaaaaaa/impacteffect/footsteps/ai_tyrant_metal\n") != NULL);
    sh_script_map_end();

    /* what the engine cannot do is answered with the reason, not an error */
    g_no_targeter = 1; g_no_ribbon = 1; g_no_table = 1;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  print('add ' .. table.concat({tostring(self:laser_add('laser_source_1'))}, ' '))\n"
        "  local a, why = self:laser_add('laser_source_1')\n"
        "  print('why ' .. tostring(why))\n"
        "  local b, why2 = self:rear_footsteps('a', 'b')\n"
        "  print('feet ' .. tostring(b) .. ' ' .. tostring(why2))\n"
        "  print('remove ' .. tostring(self:laser_remove('laser_source_1')))\n"
        "end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "add false\n") != NULL);
    CHECK(strstr(log, "why the demon has no laser targeter (its entityDef names no aicomponent_lasertargeter decl)\n") != NULL);
    CHECK(strstr(log, "feet false one of the two footstep tables is not a loaded projectileImpactEffect decl\n") != NULL);
    CHECK(strstr(log, "remove false\n") != NULL);
    sh_script_map_end();
    g_no_targeter = 0;
    CHECK(start("api = 1\non.think('ai/brute', function(self)\n"
                "  local a, why = self:laser_add('muzzlereference', 'ai/none')\n  print('ribbon ' .. tostring(a) .. ' ' .. why)\nend)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "ribbon false no ribbon decl of that name is loaded\n") != NULL);
    sh_script_map_end();
    g_no_ribbon = 0; g_no_table = 0;

    expect_stop("self:laser_add()", "\"laser_add\" needs a model tag");
    expect_stop("self:laser_add('a b')", "is not a usable name");
    expect_stop("self:rear_footsteps('x')", "\"rear_footsteps\" needs a name here, got nothing");
    {
        sh_script_ai_engine bare = g_fake;
        bare.laser_add = NULL;
        bare.laser_remove = NULL;
        bare.rear_footsteps = NULL;
        sh_script_ai_set_engine(&bare);
        expect_stop("self:laser_add('t')", "\"laser_add\" is not available in this session");
        expect_stop("self:laser_remove('t')", "\"laser_remove\" is not available in this session");
        expect_stop("self:rear_footsteps('a', 'b')", "\"rear_footsteps\" is not available in this session");
        sh_script_ai_set_engine(&g_fake);
    }
}

static void test_brain_refusals(void)
{
    printf("-- the brain's calls refuse plainly\n");
    expect_stop("self:recoil(2)", "\"recoil\" needs a weight from 0 (no recoil) to 1 (full), got 2");
    expect_stop("self:weapon_use(5)", "\"weapon_use\" needs the entry's name (a string)");
    expect_stop("self:aim_point(5)", "\"aim_point\" needs a position");
    expect_stop("self:animation_fits('evade/side', {tests='TF_FLY'})", "\"animation_fits\" does not know the test \"TF_FLY\"");
    expect_stop("self:animation_fits('a b')", "\"animation_fits\": \"a b\" is not an animWeb node name");
    expect_stop("self:animation_fits('evade/side', {tests='TF_BOUNDS', side=-1})", "\"animation_fits\" needs the animation to try as a whole number");
    expect_stop("self:force_animation_via('idle', nil)", "\"force_animation_via\" needs the node to force first as \"subweb/state\" text, got nothing");
    expect_stop("self:firing_position({ kind = 'best' })", "\"firing_position\": kind is \"any\", \"new\", \"superior\" or \"reposition\"");
    expect_stop("self:firing_position({ near = 5 })", "\"firing_position\" knows target, kind, min, max, ideal, visible, count, path_weight and parms, not \"near\"");
    expect_stop("self:spline_clear(ent(2), 'shallow_right', 1)", "\"spline_clear\" needs the spline as a table");
    expect_stop("self:spline_clear(ent(2), { times = {0.5, 0.2}, values = {1} }, 1)", "\"spline_clear\" needs the spline's times rising from 0 to 1");
    expect_stop("self:spline_clear(ent(2), { times = {1}, values = {1} }, 1, 'TF_BOUNDS')", "\"spline_clear\" knows the flag \"TF_NAV_GROUND\" only");
    expect_stop("self:pain_string('a b')", "\"pain_string\": \"a b\" is not a usable string");
    expect_stop("self:block_pain('PAIN_SNEEZE', 1)", "\"block_pain\" does not know the pain reaction \"PAIN_SNEEZE\"");
    expect_stop("self:block_pain('falter', 9999)", "\"block_pain\" needs seconds from 0 to 600, got 9999");
}

/* force_animation_via: the via node is forced, then the destination is asked for once the web has played it; the
 * observer reports the via's blend in and out, then the destination. */
static void test_anim_force_via(void)
{
    const char *log;
    printf("-- force_animation_via\n");
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:force_animation_via('rocket_combat/idle', 'evade/left', 0.25) end\n"
        "  print('s' .. step .. ' ' .. tostring(self:animation_event('VIA_BLEND_IN_START')) .. ' ' ..\n"
        "        tostring(self:animation_event('VIA_BLEND_OUT_START')) .. ' ' .. tostring(self:animation_event('DEST_REACHED')))\n"
        "end)\n"));
    strcpy(g_ent[1].node, "rocket_combat/walk");
    tick();                                                  /* forced */
    strcpy(g_ent[1].node, "evade/left"); tick();             /* the via plays */
    strcpy(g_ent[1].node, "evade/left_out"); tick();         /* the web left it: the destination is asked for */
    strcpy(g_ent[1].node, "rocket_combat/idle"); tick();     /* reached */
    log = log_of("aaaaaaaa");
    CHECK(strstr(g_events, "1:ssaction_ForceAnimState(0,evade/left,250,0)\n") != NULL);
    CHECK(strstr(g_events, "1:ssaction_ChangeAnimState(0,rocket_combat/idle,0)\n") != NULL);
    CHECK(strstr(g_events, "ChangeAnimState(0,rocket_combat/idle") > strstr(g_events, "ForceAnimState(0,evade/left"));
    CHECK(strstr(log, "s1 false false false\n") != NULL);
    CHECK(strstr(log, "s4 true true true\n") != NULL);
    sh_script_map_end();
}

/* An order given while a step of the engine's is in flight (a turn in place):
 * the engine ends the step's stage when its own animWeb command ends, and a
 * script's order goes round that command. */
/* A mod's demon is given its gore component when it spawns; another entity is left alone. */
static void test_a_spawned_demon_gets_its_gore(void)
{
    int was;
    g_gore_calls = 0;
    was = g_ent[1].is_ai;
    g_ent[1].is_ai = 1;
    sh_script_ai_spawned(&g_ent[1]);
    CHECK(g_gore_calls == 1);
    g_ent[1].is_ai = 0;
    sh_script_ai_spawned(&g_ent[1]);
    sh_script_ai_spawned(NULL);
    CHECK(g_gore_calls == 1);
    g_ent[1].is_ai = was;
}

static void test_orders_around_a_step(void)
{
    sh_ai_step_state s = { 1, SH_AI_STAGE_MOVE_STEP, 1, -1, 0 };
    printf("-- orders around a step of the engine's\n");
    CHECK(sh_ai_step_in_flight(&s) == 1);
    s.stage = SH_AI_STAGE_ARRIVAL; CHECK(sh_ai_step_in_flight(&s) == 1);
    s.stage = SH_AI_STAGE_ARRIVAL_SOFT; CHECK(sh_ai_step_in_flight(&s) == 1);
    s.stage = 1; CHECK(sh_ai_step_in_flight(&s) == 0);            /* walking: no step */
    s.stage = SH_AI_STAGE_MOVE_STEP; s.waiting = 0; CHECK(sh_ai_step_in_flight(&s) == 0);   /* the command ended */
    s.waiting = 1; s.moving = 0; CHECK(sh_ai_step_in_flight(&s) == 0);                      /* not in the move state */
    CHECK(sh_ai_step_in_flight(NULL) == 0);

    /* A focus turn can stay in MOVE without ever selecting a step. */
    CHECK(start(
        "api = 1\n"
        "local asked = false\n"
        "on.think('ai/brute', function(self)\n"
        "  if not asked then self:hold(); asked = true end\n"
        "end)\n"));
    tick();
    g_ent[1].moving = g_ent[1].idle_turn_on = 1;
    g_ent[1].stage = SH_AI_STAGE_MOVE;
    g_ent[1].idle_turn = SH_AI_IDLETURN_COMBAT;
    g_ent[1].idle_seconds = 0.23f;
    g_events[0] = 0;
    tick();
    g_ent[1].idle_seconds = 0.5f;
    g_ent[1].stage = SH_AI_STAGE_MOVE_STEP;
    tick();
    g_ent[1].stage = SH_AI_STAGE_MOVE;
    g_native_body_busy = 1;
    tick();
    g_native_body_busy = 0;
    g_reacting = 1;
    tick();
    g_reacting = 0;
    g_ent[1].idle_turn = SH_AI_IDLETURN_RELAXED;
    tick();
    CHECK(g_events[0] == 0);
    g_ent[1].idle_turn = SH_AI_IDLETURN_COMBAT;
    tick();
    CHECK(!strcmp(g_events, "clear_move\n"));
    sh_script_map_end();

    /* Lost target during scripted combat. A stranded search can replan,
     * but reclaiming the body or a plain release ends this responsibility. */
    CHECK(start(
        "api = 1\n"
        "local frame = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  frame = frame + 1\n"
        "  if frame == 1 then self:hold(); self:release(true) end\n"
        "  if frame == 3 then self:reclaim(true) end\n"
        "  if frame == 5 then self:release() end\n"
        "end)\n"));
    tick();
    g_ent[1].moving = 1;
    g_ent[1].stage = SH_AI_STAGE_MOVE;
    g_ent[1].idle_seconds = 0.6f;
    g_events[0] = 0;
    tick();
    CHECK(!strcmp(g_events, "clear_move\n"));
    g_ent[1].idle_seconds = 0.0f;
    tick();
    g_ent[1].idle_seconds = 0.6f;
    g_events[0] = 0;
    tick();
    CHECK(g_events[0] == 0);
    tick();
    g_events[0] = 0;
    tick();
    CHECK(g_events[0] == 0);
    sh_script_map_end();

    /* Travel that lost locomotion must fail so that the controller replans. */
    CHECK(start(
        "api = 1\n"
        "local asked = false\n"
        "on.think('ai/brute', function(self)\n"
        "  if not asked then self:move_to({500,0,0}); asked = true end\n"
        "  local done, failed = self:move_done()\n"
        "  if done and failed then print('replan') end\n"
        "end)\n"));
    tick();
    g_events[0] = 0;
    g_ent[1].moving = 1;
    g_ent[1].stage = SH_AI_STAGE_MOVE;
    g_ent[1].idle_seconds = 0.6f;
    tick();
    tick();
    CHECK(!strcmp(g_events, "clear_move\n"));
    CHECK(strstr(log_of("aaaaaaaa"), "replan\n") != NULL);
    sh_script_map_end();

    /* an animation order waits for the turn; a hold with the standing turn type leaves the turn alone */
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:hold() end\n"
        "  if step == 2 then print('hold ' .. tostring(self:hold())); self:animation_state('shoot/combo_cycle') end\n"
        "  if step == 3 then self:animation_state('shoot/combo_hold', 'shoot/combo_fire') end\n"
        "end)\n"));
    g_ent[1].body_rot = 1;
    tick();                                              /* held: clear_move, idle order */
    g_ent[1].moving = 1; g_ent[1].stage = SH_AI_STAGE_MOVE_STEP; g_ent[1].waiting = 1;
    g_ent[1].idle_turn_on = 1; g_ent[1].idle_turn = SH_AI_IDLETURN_COMBAT;   /* the engine turns it in place */
    g_events[0] = 0;
    tick();                                              /* hold and an order during the turn */
    CHECK(strstr(log_of("aaaaaaaa"), "hold true\n") != NULL);
    CHECK(g_events[0] == 0);                             /* nothing reached the engine */
    tick();                                              /* a newer order takes the held one's place */
    CHECK(g_events[0] == 0);
    g_ent[1].waiting = 0; g_ent[1].stage = 1;            /* the turn ended; the engine may ask for another */
    tick();
    CHECK(!strcmp(g_events, "clear_move\n1:ssaction_ChangeAnimStateVia(0,shoot/combo_hold,shoot/combo_fire,0)\n"));
    g_events[0] = 0;
    tick();                                              /* given once */
    CHECK(g_events[0] == 0);
    sh_script_map_end();

    /* A native reaction starting during a turn cancels its queued destination,
     * even if the turn ends after the reaction is over. */
    CHECK(start(
        "api = 1\n"
        "local once = false\n"
        "on.think('ai/brute', function(self)\n"
        "  if not once then once = true; self:animation_state('shoot/combo_hold', 'shoot/combo_fire') end\n"
        "end)\n"));
    g_ent[1].moving = 1; g_ent[1].stage = SH_AI_STAGE_MOVE_STEP; g_ent[1].waiting = 1;
    g_events[0] = 0;
    tick();
    g_reacting = 1;
    tick();
    g_reacting = 0;
    g_ent[1].waiting = 0;
    tick();
    CHECK(strstr(g_events, "ssaction_ChangeAnimState") == NULL);
    sh_script_map_end();

    /* a forced order is given at once and the step's command is ended the engine's way; a move drops a held order */
    memset(&g_ent[1].moving, 0, sizeof(int) * 5);
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:animation_state('rocket_combat/idle'); self:force_animation('pain/left', 0.1) end\n"
        "  if step == 2 then self:animation_state('rocket_combat/idle'); self:move_to({x = 100, y = 0, z = 0}) end\n"
        "end)\n"));
    g_ent[1].moving = 1; g_ent[1].stage = SH_AI_STAGE_MOVE_STEP; g_ent[1].waiting = 1;
    g_ent[1].interrupts = 0;
    g_events[0] = 0;
    tick();
    CHECK(strstr(g_events, "ssaction_ChangeAnimState(") == NULL);
    CHECK(strstr(g_events, "1:ssaction_ForceAnimState(0,pain/left,100,0)\nstep_interrupt\n") != NULL);
    CHECK(g_ent[1].interrupts == 1);
    g_ent[1].waiting = 1;                                /* another step in flight */
    g_events[0] = 0;
    tick();                                              /* the order is held, then the move takes the web */
    CHECK(strstr(g_events, "ssaction_MoveToPoint(") != NULL && strstr(g_events, "ssaction_ChangeAnimState(") == NULL);
    g_ent[1].waiting = 0;
    g_events[0] = 0;
    tick();
    CHECK(strstr(g_events, "ssaction_ChangeAnimState(") == NULL);   /* dropped with the move */
    sh_script_map_end();
    memset(&g_ent[1].moving, 0, sizeof(int) * 5);
}

static void test_pain_records(void)
{
    int a, b;
    printf("-- per-demon pain records\n");
    sh_ai_pain_records_reset();
    CHECK(sh_ai_pain_string_get(&a, 5) == NULL);
    CHECK(sh_ai_pain_string_set(&a, 5, "combo") && !strcmp(sh_ai_pain_string_get(&a, 5), "combo"));
    CHECK(sh_ai_pain_string_get(&a, 6) == NULL);              /* a new entity in the same memory */
    CHECK(sh_ai_pain_string_get(&b, 5) == NULL);
    CHECK(sh_ai_pain_string_set(&a, 5, NULL) && sh_ai_pain_string_get(&a, 5) == NULL);
    CHECK(sh_ai_block_set(&a, 5, 7, 10000));
    CHECK(sh_ai_blocked(&a, 5, 7, 9999) && !sh_ai_blocked(&a, 5, 7, 10000) && !sh_ai_blocked(&a, 5, 6, 0));
    CHECK(!sh_ai_blocked(&b, 5, 7, 0) && !sh_ai_blocked(&a, 6, 7, 0));
    CHECK(!sh_ai_block_set(&a, 5, 0, 1) && !sh_ai_block_set(&a, 5, SH_AI_PAIN_REACTIONS, 1));
    sh_ai_pain_records_reset();
    CHECK(!sh_ai_blocked(&a, 5, 7, 0));
}

/* The pain-string stub on a synthetic pain request: the two loads the stub
 * replaces, then the request reads its string from [rbp+0x88]. */
static const char *g_stub_answer;
static void *g_stub_seen;
static const char *stub_fetch(void *ai) { g_stub_seen = ai; return g_stub_answer; }

static void test_pain_stub(void)
{
    static const uint8_t fn_head[] = { 0x53, 0x55, 0x48, 0x89, 0xCB, 0x48, 0x89, 0xD5 };   /* push rbx, rbp; rbx=rcx; rbp=rdx */
    static const uint8_t fn_tail[] = { 0x48, 0x89, 0x4D, 0x50,                           /* mov [rbp+0x50],rcx */
                                       0x48, 0x8B, 0x85, 0x88, 0x00, 0x00, 0x00,         /* mov rax,[rbp+0x88] */
                                       0x5D, 0x5B, 0xC3 };
    uint8_t *mem = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    uint8_t *fn, *site, *tramp, *stub;
    static uint8_t ai[0xC200], decl[0x100], frame[0x100];
    const char *(*call)(void *, void *);
    const char *engine_string = "engine", *r;
    void *p;
    size_t n;
    printf("-- the pain-string stub\n");
    CHECK(mem != NULL);
    if (!mem) return;
    fn = mem; site = fn + sizeof fn_head; tramp = mem + 256; stub = mem + 512;
    memcpy(fn, fn_head, sizeof fn_head);
    memcpy(site, k_ai_pain_stolen, SH_AI_PAIN_STUB_STOLEN);
    memcpy(site + SH_AI_PAIN_STUB_STOLEN, fn_tail, sizeof fn_tail);
    /* the trampoline: the stolen loads, then back after them */
    memcpy(tramp, k_ai_pain_stolen, SH_AI_PAIN_STUB_STOLEN);
    tramp[14] = 0xFF; tramp[15] = 0x25; memset(tramp + 16, 0, 4);
    p = site + SH_AI_PAIN_STUB_STOLEN; memcpy(tramp + 20, &p, 8);
    n = sh_ai_pain_stub_build(stub, SH_AI_PAIN_STUB_SIZE, (const void *)stub_fetch, tramp);
    CHECK(n > 0 && n <= SH_AI_PAIN_STUB_SIZE);
    CHECK(sh_ai_pain_stub_build(stub, 100, (const void *)stub_fetch, tramp) == 0);
    /* the 14-byte jump at the site */
    site[0] = 0xFF; site[1] = 0x25; memset(site + 2, 0, 4);
    p = stub; memcpy(site + 6, &p, 8);
    FlushInstructionCache(GetCurrentProcess(), mem, 4096);
    p = decl; memcpy(ai + 0xC120, &p, 8);
    p = (void *)(uintptr_t)0x1234; memcpy(decl + 0x90, &p, 8);
    memcpy(frame + 0x88, &engine_string, 8);
    call = (const char *(*)(void *, void *))fn;
    g_stub_answer = "combo";
    r = call(ai, frame);
    CHECK(r == g_stub_answer && g_stub_seen == ai);
    CHECK(*(uint64_t *)(frame + 0x50) == 0x1234);          /* the stolen loads still ran */
    memcpy(frame + 0x88, &engine_string, 8);
    g_stub_answer = NULL;
    r = call(ai, frame);
    CHECK(r == engine_string);                              /* no script string: the engine's own */
    VirtualFree(mem, 0, MEM_RELEASE);
}

/* test only: ai_anim(self, node, [via], [blend_ms]) is what the entity calls
 * animation_state and force_animation do for a demon (sh_script_ai_anim). */
static int t_ai_anim(lua_State *L)
{
    uint64_t h = sh_script_check_entity(L, 1, "ai_anim");
    const char *node = luaL_checkstring(L, 2);
    const char *via = lua_isnoneornil(L, 3) ? NULL : luaL_checkstring(L, 3);
    int force = !lua_isnoneornil(L, 4);
    lua_pushboolean(L, sh_script_ai_anim(g_fake.entity((sh_script_handle)h), (sh_script_handle)h, node, via, force,
                                         force ? (int)luaL_checkinteger(L, 4) : 0));
    return 1;
}

/* Posed legs: the rig's target and pole from the legs as the clips pose them. A root turned a quarter about z
 * and moved; hips, a thigh turned 60 degrees about its own length, a shin and a foot straight down; the target
 * and the pole under the root. */
static float g_leg_hip[3], g_leg_parent_q[4], g_leg_target[3];
static int fake_leg_solve(void *leg, const float hip[3], const float parent_q[4], const float target[3],
                          const float target_q[4], float thigh_q[4])
{
    (void)target_q;
    if (!leg) return 0;
    memcpy(g_leg_hip, hip, sizeof g_leg_hip);
    memcpy(g_leg_parent_q, parent_q, sizeof g_leg_parent_q);
    memcpy(g_leg_target, target, sizeof g_leg_target);
    /* the rig's answer with no swivel: the thigh as its parent stands */
    memcpy(thigh_q, parent_q, 4 * sizeof(float));
    return 1;
}

static int near3(const float *a, float x, float y, float z)
{
    return fabsf(a[0] - x) < 1e-4f && fabsf(a[1] - y) < 1e-4f && fabsf(a[2] - z) < 1e-4f;
}

static void test_posed_legs(void)
{
    static const int16_t parents[7] = { -1, 0, 1, 2, 3, 0, 0 };
    const float r = 0.70710678f, s30 = 0.5f, c30 = 0.8660254f;
    struct { float t[3]; float pad; } lt[7] = {
        { { 5, 6, 7 }, 0 }, { { 0, 0, 100 }, 0 }, { { 10, 0, 0 }, 0 }, { { 0, 0, -40 }, 0 }, { { 0, 0, -40 }, 0 },
        { { 1, 2, 3 }, 0 }, { { 4, 5, 6 }, 0 }
    };
    float lq[7][4] = {
        { 0, 0, 0.70710678f, 0.70710678f }, { 0, 0, 0, 1 }, { 0, 0, 0.5f, 0.8660254f }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 },
        { 0, 0, 0, 1 }, { 0, 0, 0, 1 }
    };
    sh_ai_leg_pose pose;
    sh_ai_leg_joints j = { 1, 5, 6, 2, 2, 4 };
    int leg = 0;
    const char *log;
    printf("-- posed legs: the target is the foot under the target's parent, the pole the thigh's turn about the leg\n");
    pose.parents = parents; pose.joints = 7;
    pose.lt = (uint8_t *)lt; pose.lt_stride = (int)sizeof lt[0];
    pose.lq = (uint8_t *)lq; pose.lq_stride = (int)sizeof lq[0];
    CHECK(sh_ai_posed_leg(&pose, &j, fake_leg_solve, &leg) == 1);
    /* what the solve is asked: the hip's place, the parent's rotation and the foot's place, all in model space */
    CHECK(near3(g_leg_hip, 5, 16, 107));
    CHECK(near3(g_leg_parent_q, 0, 0, r) && fabsf(g_leg_parent_q[3] - r) < 1e-4f);
    CHECK(near3(g_leg_target, 5, 16, 27));
    /* the target: the foot in the root's frame; its rotation the foot's there (60 degrees about z) */
    CHECK(near3(lt[5].t, 10, 0, 20));
    CHECK(near3(lq[5], 0, 0, s30) && fabsf(lq[5][3] - c30) < 1e-4f);
    /* the pole: the thigh stands 60 degrees about +z from the solved one and the leg points down -z */
    CHECK(near3(lq[6], -s30, 0, 0) && fabsf(lq[6][3] - c30) < 1e-4f);
    /* nothing else moved */
    CHECK(near3(lt[4].t, 0, 0, -40) && near3(lt[6].t, 4, 5, 6) && near3(lq[2], 0, 0, s30));
    printf("-- posed legs: a joint out of range, a leg of no length and a refused solve write nothing\n");
    lt[5].t[0] = 1; lt[5].t[1] = 2; lt[5].t[2] = 3;
    j.foot = 9;
    CHECK(sh_ai_posed_leg(&pose, &j, fake_leg_solve, &leg) == 0);
    j.foot = 2;
    CHECK(sh_ai_posed_leg(&pose, &j, fake_leg_solve, &leg) == 0);
    j.foot = 4;
    CHECK(sh_ai_posed_leg(&pose, &j, fake_leg_solve, NULL) == 0);
    CHECK(near3(lt[5].t, 1, 2, 3));

    printf("-- posed_legs asks the engine once and says why when the model has no leg rig\n");
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  print('legs ' .. tostring(self:posed_legs()))\n"
        "end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "legs true\n") != NULL);
    CHECK(strstr(g_events, "posed_legs\n") != NULL);
    sh_script_map_end();
    g_no_rig = 1;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  local ok, why = self:posed_legs()\n"
        "  print('legs ' .. tostring(ok) .. ' ' .. tostring(why))\n"
        "end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "legs false the demon's model has no leg rig") != NULL);
    sh_script_map_end();
    g_no_rig = 0;
}

static void test_fk_reference_pose(void)
{
    /* a subgraph whose effectors are fkEffector_t rows: the first names a poseReferenceAnim (its idStr's length at
     * +0x28), the second names none */
    uint8_t sub[0x78], effs[2 * SH_AI_FK_EFFECTOR_SIZE];
    const void *address[2];
    uint8_t *data = effs;
    int count = 2, len = 14;
    const char *log;
    printf("-- fk reference pose: an effector names a poseReferenceAnim when its idStr is not empty\n");
    memset(sub, 0, sizeof sub);
    memset(effs, 0, sizeof effs);
    memcpy(sub + SH_AI_FK_SUBGRAPH_EFFECTORS, &data, sizeof data);
    memcpy(sub + SH_AI_FK_SUBGRAPH_EFFECTORS + 8, &count, sizeof count);
    memcpy(effs + SH_AI_FK_EFFECTOR_REF_LEN, &len, sizeof len);
    address[0] = sub; address[1] = NULL;
    CHECK(sh_ai_fk_reference_named(address, 0) == 1);
    CHECK(sh_ai_fk_reference_named(address, 1) == 0);
    printf("-- fk reference pose: an index out of the list, no subgraph or no address names nothing\n");
    CHECK(sh_ai_fk_reference_named(address, 2) == 0);
    CHECK(sh_ai_fk_reference_named(address, -1) == 0);
    address[0] = NULL;
    CHECK(sh_ai_fk_reference_named(address, 0) == 0);
    CHECK(sh_ai_fk_reference_named(NULL, 0) == 0);

    printf("-- fk_reference_pose asks the engine and answers true\n");
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step ~= 1 then return end\n"
        "  print('fkref ' .. tostring(self:fk_reference_pose()))\n"
        "end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "fkref true\n") != NULL);
    CHECK(strstr(g_events, "fk_reference_pose\n") != NULL);
    sh_script_map_end();
}

/* eternal_interrupts: a change and a forced via carry DOOM Eternal's MULTI; a forced node keeps the game's YES and
 * the via's destination (the second leg of DOOM Eternal's one command) the game's NO; without the call nothing
 * is written. */
static int followed_by_mode(const char *events, const char *line)
{
    const char *at = strstr(events, line);
    if (!at) return -1;
    return !strncmp(at + strlen(line), "1:interrupt_blend(2)\n", 21);
}

static void test_eternal_interrupts(void)
{
    const char *c;
    printf("-- interrupts: the mode of DOOM Eternal's command by the kind of order\n");
    CHECK(sh_ai_order_interrupt(SH_AI_ORDER_CHANGE) == SH_AI_INTR_BLEND_MULTI);
    CHECK(sh_ai_order_interrupt(SH_AI_ORDER_FORCE_VIA) == SH_AI_INTR_BLEND_MULTI);
    CHECK(sh_ai_order_interrupt(SH_AI_ORDER_FORCE) == -1);
    CHECK(sh_ai_order_interrupt(SH_AI_ORDER_VIA_DEST) == -1);
    printf("-- eternal_interrupts: the orders after it carry the mode, the ones before do not\n");
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then self:animation_state('rocket_combat/walk') end\n"
        "  if step == 2 then print('intr ' .. tostring(self:eternal_interrupts())); self:animation_state('melee') end\n"
        "  if step == 3 then self:force_animation('pain/left', 0.1) end\n"
        "  if step == 4 then self:force_animation_via('rocket_combat/idle', 'evade/left', 0.25) end\n"
        "end)\n"));
    strcpy(g_ent[1].node, "rocket_combat/run");
    tick(); tick(); tick(); tick();
    strcpy(g_ent[1].node, "evade/left"); tick();
    strcpy(g_ent[1].node, "evade/left_out"); tick();
    CHECK(strstr(log_of("aaaaaaaa"), "intr true\n") != NULL);
    CHECK(followed_by_mode(g_events, "1:ssaction_ChangeAnimState(0,rocket_combat/walk,0)\n") == 0);
    CHECK(followed_by_mode(g_events, "1:ssaction_ChangeAnimState(0,rocket_combat/melee,0)\n") == 1);
    CHECK(followed_by_mode(g_events, "1:ssaction_ForceAnimState(0,pain/left,100,0)\n") == 0);
    CHECK(followed_by_mode(g_events, "1:ssaction_ForceAnimState(0,evade/left,250,0)\n") == 1);
    c = strstr(g_events, "1:ssaction_ChangeAnimState(0,rocket_combat/idle,0)\n");   /* the via's destination */
    CHECK(c != NULL && followed_by_mode(c, "1:ssaction_ChangeAnimState(0,rocket_combat/idle,0)\n") == 0);
    sh_script_map_end();
}

/* destructible: DOOM Eternal's activation law, the registry and the script call. */
static float g_rv[16];
static int g_ri;
static float seq_rand(void *s) { (void)s; return g_rv[g_ri++ % 16]; }

static int dd_near3(const float a[3], float x, float y, float z, float tol)
{
    return fabsf(a[0] - x) <= tol && fabsf(a[1] - y) <= tol && fabsf(a[2] - z) <= tol;
}

static void test_destructible(void)
{
    /* an owner turned 90 degrees (forward +y, left -x, up +z), at the origin */
    const float org[3] = { 0, 0, 0 }, axis[9] = { 0, 1, 0, -1, 0, 0, 0, 0, 1 }, up[3] = { 0, 0, 1 };
    const float right_piece[3] = { 30, 5, 100 }, left_piece[3] = { -30, 5, 100 };
    const char *chain[2] = { "mods/aaaaaaaa/breakable/tyrant/chest", "breakable/default" };
    sh_ai_destruct_piece p;
    sh_ai_destruct_spec s, got;
    float lin[3], ang[3];
    int i;
    printf("-- destructible: DOOM Eternal's law\n");
    memset(&p, 0, sizeof p);
    /* the Tyrant's chunks: angel wings 3..8 m/s, limitAngles 20/60, positional, the owner's frame; force z 3 at 8 m/s
     * and 2 rad/s (52.49 units a metre) */
    p.preset = SH_AI_PRESET_ANGEL_WINGS; p.lin_min = 157.48f; p.lin_max = 419.95f; p.spin_min = 3; p.spin_max = 8;
    p.pitch = 20; p.yaw = 60; p.owner_frame = 1; p.dir[2] = 3; p.speed = 419.95f; p.spin = 2;
    for (i = 0; i < 16; i++) g_rv[i] = 0.5f;           /* the middle of every range: no jitter, the mean speeds */
    g_ri = 0;
    sh_ai_destruct_velocity(&p, org, axis, up, left_piece, 1574.8f, 31.42f, seq_rand, NULL, lin, ang);
    /* a piece on the owner's left (-x) flies left at the mean 288.7 and up at 419.95; spins about left at 5.5 + 2 up */
    CHECK(dd_near3(lin, -288.7f, 0.0f, 419.95f, 0.1f));
    CHECK(dd_near3(ang, -5.5f, 0.0f, 2.0f, 0.001f));
    g_ri = 0;
    sh_ai_destruct_velocity(&p, org, axis, up, right_piece, 1574.8f, 31.42f, seq_rand, NULL, lin, ang);
    CHECK(dd_near3(lin, 288.7f, 0.0f, 419.95f, 0.1f));    /* the other side flies right */
    for (i = 0; i < 16; i++) g_rv[i] = 0.0f;           /* the low ends: -10 pitch, -30 yaw, the min speeds */
    g_ri = 0;
    sh_ai_destruct_velocity(&p, org, axis, up, right_piece, 1574.8f, 31.42f, seq_rand, NULL, lin, ang);
    CHECK(fabsf(sqrtf(lin[0] * lin[0] + lin[1] * lin[1] + (lin[2] - 419.95f) * (lin[2] - 419.95f)) - 157.48f) < 0.1f);
    CHECK(lin[2] > 419.95f);                           /* id's negative pitch tilts the wing up */
    /* A cone with zero spread follows the hit. A yaw at the edge of its range rotates that direction. */
    memset(&p, 0, sizeof p);
    p.preset = SH_AI_PRESET_CONE; p.lin_min = p.lin_max = 100; p.spin_min = p.spin_max = 2;
    sh_ai_destruct_velocity(&p, org, axis, axis + 3, right_piece, 0, 0, seq_rand, NULL, lin, ang);
    CHECK(dd_near3(lin, -100, 0, 0, 0.01f) && dd_near3(ang, -2, 0, 0, 0.001f));
    p.yaw = 180; g_ri = 0; g_rv[0] = 1.0f;
    sh_ai_destruct_velocity(&p, org, axis, axis + 3, right_piece, 0, 0, seq_rand, NULL, lin, ang);
    CHECK(dd_near3(lin, 0, -100, 0, 0.01f));
    /* spherical, restrictBottomAngle 60: the draw 0 is straight up, the draw 1 is 30 degrees below the horizon */
    memset(&p, 0, sizeof p);
    p.preset = SH_AI_PRESET_SPHERICAL; p.lin_min = p.lin_max = 100; p.bottom = 60;
    for (i = 0; i < 16; i++) g_rv[i] = 0.0f;
    g_ri = 0;
    sh_ai_destruct_velocity(&p, org, axis, up, right_piece, 0, 0, seq_rand, NULL, lin, ang);
    CHECK(dd_near3(lin, 0, 0, 100, 0.01f));
    for (i = 0; i < 16; i++) g_rv[i] = 0.99999f;
    g_ri = 0;
    sh_ai_destruct_velocity(&p, org, axis, up, right_piece, 0, 0, seq_rand, NULL, lin, ang);
    CHECK(fabsf(lin[2] + 50.0f) < 0.1f);
    /* a custom preset has no preset speed: the force alone; the caps hold */
    memset(&p, 0, sizeof p);
    p.dir[2] = 1; p.speed = 2000; p.spin = 50;
    sh_ai_destruct_velocity(&p, org, axis, up, right_piece, 1574.8f, 31.42f, seq_rand, NULL, lin, ang);
    CHECK(dd_near3(lin, 0, 0, 1574.8f, 0.1f) && dd_near3(ang, 0, 0, 31.42f, 0.001f));
    p.speed = -104.99f; p.spin = -2;
    sh_ai_destruct_velocity(&p, org, axis, up, right_piece, 1574.8f, 31.42f, seq_rand, NULL, lin, ang);
    CHECK(dd_near3(lin, 0, 0, -104.99f, 0.01f) && dd_near3(ang, 0, 0, -2, 0.001f));
    printf("-- destructible: the registry\n");
    memset(&s, 0, sizeof s);
    {
        /* more pieces than any fixed table held (the registry keeps every one, a copy of its own) */
        static sh_ai_destruct_piece many[40];
        memset(many, 0, sizeof many);
        many[0].preset = SH_AI_PRESET_ANGEL_WINGS;
        many[39].preset = SH_AI_PRESET_SPHERICAL;
        s.ignore_external = 1; s.max_speed = 1574.8f; s.n = 40; s.piece = many;
    }
    sh_ai_destructible_reset();
    CHECK(!sh_ai_destructible_find(chain, 2, &got));
    CHECK(sh_ai_destructible_add("mods/aaaaaaaa/breakable/tyrant/chest", &s) == 1);
    CHECK(sh_ai_destructible_find(chain, 2, &got) == 1 && got.ignore_external == 1 && got.n == 40);
    CHECK(got.piece && got.piece != s.piece && got.piece[0].preset == SH_AI_PRESET_ANGEL_WINGS &&
          got.piece[39].preset == SH_AI_PRESET_SPHERICAL);
    {
        /* any number of defs */
        char def[64];
        int k, all = 1;
        for (k = 0; k < 100; k++) {
            _snprintf_s(def, sizeof def, _TRUNCATE, "mods/aaaaaaaa/breakable/many/%d", k);
            all &= sh_ai_destructible_add(def, &s) == 1;
        }
        CHECK(all);
        chain[0] = "mods/aaaaaaaa/breakable/many/99";
        CHECK(sh_ai_destructible_find(chain, 2, &got) == 1 && got.n == 40);
        chain[0] = "mods/aaaaaaaa/breakable/tyrant/chest";
    }
    s.n = 0;
    CHECK(sh_ai_destructible_add("mods/aaaaaaaa/breakable/tyrant/x", &s) == 0);
    sh_ai_destructible_reset();
    CHECK(!sh_ai_destructible_find(chain, 2, &got));
    printf("-- destructible: the script call\n");
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "print('dd ' .. tostring(ai.destructible('breakable/tyrant/chest', { ignore_external = true, max_speed = 1574.8,\n"
        "  max_spin = 31.42, pieces = { { preset = 4, min = 157.48, max = 419.95, spin_min = 3, spin_max = 8,\n"
        "  pitch = 20, yaw = 60, owner = true, dir = { 0, 0, 3 }, speed = -104.99, spin = -2 } } })))\n"));
    CHECK(strstr(log_of("aaaaaaaa"), "dd true\n") != NULL);
    CHECK(strstr(g_events, "destructible\n") != NULL);
    CHECK(sh_ai_destructible_find(chain, 2, &got) == 1 && got.ignore_external && got.n == 1 &&
          got.piece[0].preset == 4 && got.piece[0].owner_frame && fabsf(got.piece[0].dir[2] - 3.0f) < 1e-6f &&
          fabsf(got.max_spin - 31.42f) < 1e-4f && fabsf(got.piece[0].speed + 104.99f) < 0.01f &&
          got.piece[0].spin == -2);
    sh_script_map_end();
    sh_ai_destructible_reset();
    CHECK(start("api = 1\nprint(ai.destructible('breakable/tyrant/chest', { pieces = { { preset = 2, pitch = 35, yaw = 90 } } }))\n"));
    CHECK(sh_ai_destructible_find(chain, 2, &got) && got.piece[0].pitch == 35 && got.piece[0].yaw == 90);
    sh_script_map_end();
    sh_ai_destructible_reset();
    CHECK(start("api = 1\nprint(select(2, ai.destructible('breakable/tyrant/chest', { pieces = { { preset = 5 } } })))\n"));
    CHECK(strstr(log_of("aaaaaaaa"), "thru-square preset, which Snapmap+ does not carry") != NULL);
    CHECK(!sh_ai_destructible_find(chain, 2, &got));
    sh_script_map_end();
    g_destructible_ready = 0;
    CHECK(start("api = 1\nprint('dd ' .. tostring(ai.destructible('breakable/tyrant/chest', { pieces = { {} } })))\n"));
    CHECK(strstr(log_of("aaaaaaaa"), "dd false\n") != NULL);
    sh_script_map_end();
    g_destructible_ready = 1;
    (void)start("api = 1\nai.destructible('breakable/tyrant/chest', { pieces = {} })\n");
    CHECK(strstr(stop_of("aaaaaaaa"), "needs at least one piece in pieces") != NULL);
    sh_script_map_end();
    (void)start("api = 1\nai.destructible('mods/bbbbbbbb/breakable/x', { pieces = { {} } })\n");
    CHECK(strstr(stop_of("aaaaaaaa"), "belongs to another mod") != NULL);
    sh_script_map_end();
    sh_ai_destructible_reset();
    printf("-- destructible: the explosion fx draw on the pieces\n");
    {
        static unsigned char phys[0x200], mgrs[2 * SH_AI_FXM_SIZE];
        void *model = (void *)(uintptr_t)0x1234, *other = (void *)(uintptr_t)0x5678;
        memset(phys, 0, sizeof phys);
        memset(mgrs, 0, sizeof mgrs);
        *(unsigned char **)(phys + SH_AI_FXB_EXPLOSION_FX) = mgrs;
        *(int *)(phys + SH_AI_FXB_EXPLOSION_FX + 8) = 2;
        *(void **)(phys + SH_AI_FXB_MODEL) = model;
        *(void **)(mgrs + SH_AI_FXM_SIZE + SH_AI_FXM_RM) = other;      /* a manager with a model keeps it */
        CHECK(sh_ai_destruct_fx_model(phys) == 1);
        CHECK(*(void **)(mgrs + SH_AI_FXM_RM) == model && *(void **)(mgrs + SH_AI_FXM_SIZE + SH_AI_FXM_RM) == other);
        CHECK(sh_ai_destruct_fx_model(phys) == 0);
        *(void **)(phys + SH_AI_FXB_MODEL) = NULL;
        *(void **)(mgrs + SH_AI_FXM_RM) = NULL;
        CHECK(sh_ai_destruct_fx_model(phys) == 0 && *(void **)(mgrs + SH_AI_FXM_RM) == NULL);
        *(void **)(phys + SH_AI_FXB_MODEL) = model;
        *(int *)(phys + SH_AI_FXB_EXPLOSION_FX + 8) = 0;
        CHECK(sh_ai_destruct_fx_model(phys) == 0);
        CHECK(sh_ai_destruct_fx_model(NULL) == 0);
    }
}

/* wound_damage_counts: the rule, the per-demon per-wound counters, and the script call. */
static void test_wound_damage_counts(void)
{
    static const struct { float threshold, sum, damage; int gates; float sum_after; int pass; } rows[] = {
        { 690, 0, 200, 1, 200, 0 },        /* below the threshold */
        { 690, 600, 100, 1, 700, 1 },      /* crosses it on this hit */
        { 690, 690, 0, 1, 690, 1 },        /* reached already: a hit that passes the gates opens it */
        { 690, 600, 500, 0, 600, 0 },      /* the gates refused: never counts, never opens */
        { 690, 0, -50, 1, 0, 0 },          /* a negative damage adds nothing */
        { 0, 0, 10, 1, 10, 1 },            /* no threshold: the game's gate passes */
        { -1, 0, 10, 1, 10, 1 },
        { 0, 0, 10, 0, 0, 0 },             /* ... but not past the other gates */
    };
    const int A = 13, B = 14;
    float sum, wa = 0, wb = 0;
    int i, wound1, wound2, rec1[4], rec2[4];
    sh_script_handle_change ch[8];
    printf("-- wound damage counts: the rule\n");
    for (i = 0; i < (int)(sizeof rows / sizeof rows[0]); i++) {
        sum = rows[i].sum;
        CHECK(sh_wound_count_step(rows[i].threshold, &sum, rows[i].damage, rows[i].gates) == rows[i].pass);
        CHECK(sum == rows[i].sum_after);
    }
    CHECK(sh_wound_count_step(690, NULL, 10, 1) == 0);
    printf("-- wound damage counts: the threshold, total or a fraction of max health\n");
    CHECK(sh_wound_count_threshold(690, -1, 4000) == 690);
    CHECK(sh_wound_count_threshold(690, 0.25f, 4000) == 1000);
    CHECK(sh_wound_count_threshold(690, 0, 4000) == 0);            /* relative 0 is a fraction: no threshold */
    sum = 0;
    CHECK(sh_wound_count_step(sh_wound_count_threshold(0, 0.25f, 4000), &sum, 600, 1) == 0);
    CHECK(sh_wound_count_step(sh_wound_count_threshold(0, 0.25f, 4000), &sum, 400, 1) == 1 && sum == 1000);

    printf("-- wound damage counts: per demon, per wound\n");
    g_ent[A].live = g_ent[B].live = 1;
    memset(rec1, 0, sizeof rec1);
    memset(rec2, 0, sizeof rec2);
    rec1[0] = 1; rec2[0] = 2;
    sh_wound_count_reset();
    CHECK(!sh_wound_count_on(&g_ent[A], A));
    CHECK(sh_wound_count_hit(&g_ent[A], A, &wound1, rec1, 1, 690, 400, 1) == -1);   /* not asked: the game's rule */
    CHECK(sh_wound_count_set(&g_ent[A], A, 1) == 1 && sh_wound_count_on(&g_ent[A], A));
    CHECK(!sh_wound_count_on(&g_ent[A], B) && !sh_wound_count_on(&g_ent[B], B));     /* another spawn, another demon */
    CHECK(sh_wound_count_hit(&g_ent[A], A, &wound1, rec1, 1, 690, 400, 1) == 0);
    CHECK(sh_wound_count_hit(&g_ent[A], A, &wound1, rec1, 1, 690, 400, 1) == 0);     /* the same hit again: once */
    wa = sh_wound_count_sum(&g_ent[A], A, &wound1);
    CHECK(wa == 400);
    CHECK(sh_wound_count_hit(&g_ent[A], A, &wound2, rec1, 1, 690, 400, 1) == 0);     /* the same hit, another wound */
    CHECK(sh_wound_count_hit(&g_ent[A], A, &wound2, rec2, 2, 690, 300, 0) == 0);     /* refused: not counted */
    wb = sh_wound_count_sum(&g_ent[A], A, &wound2);
    CHECK(wb == 400);
    CHECK(sh_wound_count_hit(&g_ent[A], A, &wound1, rec2, 2, 690, 300, 1) == 1);     /* 700: wound 1 opens */
    CHECK(sh_wound_count_sum(&g_ent[A], A, &wound1) == 700 && sh_wound_count_sum(&g_ent[A], A, &wound2) == 400);
    CHECK(sh_wound_count_hit(&g_ent[A], A, NULL, rec2, 2, 690, 300, 1) == -1);
    CHECK(sh_wound_count_set(&g_ent[A], A, 1) == 1 && sh_wound_count_sum(&g_ent[A], A, &wound1) == 700);  /* kept */
    CHECK(sh_wound_count_mark(rec1) != sh_wound_count_mark(rec2) && sh_wound_count_mark(NULL) == 0);
    printf("-- wound damage counts: off, and the counters go with the demon\n");
    CHECK(sh_wound_count_set(&g_ent[A], A, 0) == 1 && !sh_wound_count_on(&g_ent[A], A));
    CHECK(sh_wound_count_sum(&g_ent[A], A, &wound1) == 0);
    CHECK(sh_wound_count_set(&g_ent[B], B, 1) == 1);
    CHECK(sh_wound_count_hit(&g_ent[B], B, &wound1, rec1, 1, 690, 100, 1) == 0);
    sh_wound_count_gone(B);
    CHECK(!sh_wound_count_on(&g_ent[B], B) && sh_wound_count_sum(&g_ent[B], B, &wound1) == 0);
    /* the handle table's sweep releases a demon that is gone, and its counters go with it */
    CHECK(sh_wound_count_set(&g_ent[B], B, 1) == 1);
    CHECK(sh_script_handles_ref((uint32_t)B) != 0);
    g_ent[B].live = 0;
    (void)sh_script_handles_sweep(ch, 8);
    CHECK(!sh_wound_count_on(&g_ent[B], B));
    /* a record whose demon is gone (the resolver gives none for its spawn id) is reused for another; a
     * live demon's is not */
    {
        static fent gone1, gone2;
        sh_wound_count_reset();
        CHECK(sh_wound_count_set(&g_ent[A], A, 1) == 1);
        CHECK(sh_wound_count_set(&gone1, 1000u, 1) == 1 && sh_wound_count_on(&gone1, 1000u));
        CHECK(sh_wound_count_set(&gone2, 1001u, 1) == 1 && sh_wound_count_on(&gone2, 1001u));
        CHECK(!sh_wound_count_on(&gone1, 1000u) && sh_wound_count_on(&g_ent[A], A));
    }
    sh_wound_count_reset();
    CHECK(sh_wound_count_set(&g_ent[A], A, 1) == 1);
    sh_wound_count_reset();
    CHECK(!sh_wound_count_on(&g_ent[A], A));
    g_ent[A].live = g_ent[B].live = 0;
    (void)wa; (void)wb;

    printf("-- wound_damage_counts: the script call\n");
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "local step = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  step = step + 1\n"
        "  if step == 1 then print('wdc ' .. tostring(self:wound_damage_counts(true))) end\n"
        "  if step == 2 then print('wdc ' .. tostring(self:wound_damage_counts(false))) end\n"
        "end)\n"));
    tick(); tick();
    CHECK(strstr(log_of("aaaaaaaa"), "wdc true\nwdc true\n") != NULL);
    CHECK(strstr(g_events, "wound_damage_counts on\nwound_damage_counts off\n") != NULL);
    sh_script_map_end();
    g_wound_counts_ready = -1;
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  print('wdc ' .. tostring(self:wound_damage_counts(true)) .. ' ' .. tostring(select(2, self:wound_damage_counts(true))))\n"
        "end)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "wdc false the game's wound test could not be reached\n") != NULL);
    sh_script_map_end();
    g_wound_counts_ready = 1;
    CHECK(start("api = 1\non.think('ai/brute', function(self) self:wound_damage_counts('yes') end)\n"));
    tick();
    CHECK(strstr(stop_of("aaaaaaaa"), "\"wound_damage_counts\" needs true or false, got string") != NULL);
    sh_script_map_end();
}

/* SnapMap's Follow orders: the temp memory's order found (pure), then taken by ai:snapmap_order() through the
 * game's own tempMemory_Remove, once. */
static void test_snapmap_order(void)
{
    const char *keys[8] = { NULL, "ai_combat_state", "snapmap_forceFollowPath", NULL,
                            "snapmap_forceMoveToPosition", "snapmap_forceMoveToPosition", "snapmap_forceMoveToPosition", NULL };
    uint32_t values[8] = { 0, 9, 2, 0, 0, 0, 0, 0 };
    float p[3] = { 10.5f, -20.0f, 3.0f };
    sh_ai_order o;
    const char *log;
    printf("-- SnapMap's Follow orders reach a script-driven demon and are taken once\n");
    memcpy(values + 4, p, sizeof p);
    CHECK(sh_ai_order_find(keys, values, 8, &o) == 1 && o.kind == SH_AI_ORDER_PATH && o.spawn_id == 2);
    keys[2] = NULL;
    CHECK(sh_ai_order_find(keys, values, 8, &o) == 1 && o.kind == SH_AI_ORDER_POSITION && o.pos[0] == 10.5f &&
          o.pos[1] == -20.0f && o.pos[2] == 3.0f);
    keys[6] = "other";   /* a position needs its three slots */
    CHECK(sh_ai_order_find(keys, values, 8, &o) == 0 && o.kind == SH_AI_ORDER_NONE);
    g_events[0] = 0;
    memset(&g_order, 0, sizeof g_order);
    g_order.kind = SH_AI_ORDER_ENTITY;
    g_order.spawn_id = 2;
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  local _, o = self:snapmap_order()\n"
        "  if o then print('order ' .. o.kind .. ' ' .. tostring(o.target == ent(2))) else print('no order') end\n"
        "end)\n"));
    tick();
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "order entity true\nno order\n") != NULL);
    CHECK(strstr(g_events, "1:tempMemory_Remove(snapmap_forceFollowEntity)\n") != NULL);
    if (g_fail) printf("order log:\n%s\nevents:\n%s", log, g_events);
    sh_script_map_end();
}

static void test_stationary_enemy_native_path(void)
{
    const char *brain =
        "api = 1\n"
        "local n, handoffs = 0, 0\n"
        "require('enemy').bind('ai/brute', {\n"
        " manual_orders='raw', suspend=function() handoffs=handoffs+1; print('handoff '..handoffs) end,\n"
        " spawn=function() end, remove=function() end, projectile=function() end,\n"
        " damage=function() end, death=function() print('died') end,\n"
        " pain=function(e) e:stop(); print('felt pain') end, frame=function() print('frame') end,\n"
        " think=function(e) n=n+1; print('think '..n); local _, o = e:snapmap_order(); if o then print(o.kind) end end\n"
        "})\n";
    sh_script_handle actor;
    const char *log;
    int mod;
    g_order.kind = SH_AI_ORDER_NONE;
    g_native_body_busy = 0;
    CHECK(start(brain));
    g_order_reads = 0;
    tick();
    if (!strstr(log_of("aaaaaaaa"), "think 1\n")) printf("stationary stop: %s\n",stop_of("aaaaaaaa"));
    CHECK(g_order_reads == 1 && strstr(log_of("aaaaaaaa"), "think 1\n"));
    actor = sh_script_handles_find(1, &mod);
    g_order.kind = SH_AI_ORDER_PATH;
    g_order.spawn_id = 2;
    tick();
    CHECK(g_order.kind == SH_AI_ORDER_PATH && strstr(g_events, "release\n"));
    g_order.spawn_id = 3; /* A new path replaces the first while the stock parent waits. */
    tick();
    CHECK(g_order.kind == SH_AI_ORDER_PATH && g_order.spawn_id == 3);
    g_order.kind = SH_AI_ORDER_NONE; /* The real engine removes its entry when it enters the path. */
    g_native_body_busy = 1;
    sh_script_queue_post(mod, SH_SCRIPT_EV_ANIM, actor, 0, 0, 0, "eternal", NULL);
    sh_script_queue_post(mod, SH_SCRIPT_EV_PAIN, actor, 0, 0, 0, "test", NULL);
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "felt pain\n") && !strstr(log, "frame\n") && !strstr(log, "think 2\n"));
    CHECK(strstr(log, "handoff 1\n") && !strstr(log, "handoff 2\n"));
    CHECK(!strstr(g_events, "park\n") && !strstr(g_events, "tempMemory_Remove"));
    g_native_body_busy = 0;
    g_order.kind = SH_AI_ORDER_ENTITY; g_order.spawn_id = 2;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "think 2\nentity\n"));
    g_order.kind = SH_AI_ORDER_PATH;
    tick();
    sh_script_queue_post(mod, SH_SCRIPT_EV_DEATH, actor, 0, 0, 0, "", NULL);
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "handoff 2\ndied\n") && !strstr(log, "think 3\n") && !strstr(log, "handoff 3\n"));
    CHECK(!strstr(stop_of("aaaaaaaa"), "stopped"));
    sh_script_map_end();
    g_order.kind = SH_AI_ORDER_NONE;
    CHECK(start(brain));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "think 1\n"));
    g_no_path_state = 1;
    g_order.kind = SH_AI_ORDER_PATH;
    tick();
    if (g_order.kind != SH_AI_ORDER_NONE) printf("fallback stop: %s log: %s\n",stop_of("aaaaaaaa"),log_of("aaaaaaaa"));
    CHECK(g_order.kind == SH_AI_ORDER_NONE && strstr(log_of("aaaaaaaa"), "think 2\npath\n"));
    CHECK(!strstr(g_events, "release\n"));
    g_no_path_state = 0;
    g_release_refused = 1;
    g_order.kind = SH_AI_ORDER_PATH;
    tick();
    CHECK(g_order.kind == SH_AI_ORDER_NONE && strstr(log_of("aaaaaaaa"), "think 3\npath\n"));
    g_release_refused = 0;
    CHECK(!strstr(log_of("aaaaaaaa"), "handoff "));
    {
        sh_script_ai_engine bare = g_fake;
        bare.frame = NULL;
        sh_script_ai_set_engine(&bare);
        g_order_reads = 0;
        g_frame++;
        sh_script_tick(g_frame * 0.1, 0.1);
        CHECK(g_order_reads == 2 && strstr(log_of("aaaaaaaa"), "think 4\n"));
        sh_script_ai_set_engine(&g_fake);
    }
    sh_script_map_end();
    CHECK(start("api = 1\nrequire('enemy').bind('ai/brute', {spawn=function() end, "
                "think=function() print('thinking') end})\n"));
    g_order.kind = SH_AI_ORDER_PATH;
    tick();
    CHECK(!strstr(log_of("aaaaaaaa"), "thinking"));
    g_order.kind = SH_AI_ORDER_NONE;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "thinking") && sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    sh_script_map_end();
}

/* ai:release() hands the demon back to its own behaviour until the next command; ai:anim_variable(name, value)
 * sets a variable of its anim web by name. */
static int marker_writes;
static void set_test_marker(void *memory, const void *atom, int value)
{
    ((const char **)((uint8_t *)memory + SH_AI_TEMP_KEYS))[1] = *(const char *const *)atom;
    ((int *)memory)[1] = value;
    marker_writes++;
}

static void test_scripted_combat_marker(void)
{
    struct { int values[SH_AI_TEMP_SLOTS]; const char *keys[SH_AI_TEMP_SLOTS]; } memory = {0};
    const char *key = "smp_scripted_combat";
    memory.keys[0] = "other";
    memory.values[0] = 9;
    CHECK(!sh_ai_ensure_scripted_combat(&memory, key, NULL));
    CHECK(sh_ai_ensure_scripted_combat(&memory, key, set_test_marker) && marker_writes == 1);
    CHECK(sh_ai_ensure_scripted_combat(&memory, key, set_test_marker) && marker_writes == 1);
    CHECK(sh_ai_ensure_scripted_combat(&memory, key, NULL) && memory.values[0] == 9);
}

static void test_park_slot_lifetime(void)
{
    sh_ai_park_slot slots[3] = {0};
    fent gone = {0};
    g_ent[1].live = g_ent[2].live = 1;
    slots[0].ai = &gone;
    slots[0].spawn_id = 1;  /* This ID now resolves to a different actor. */
    slots[1].ai = &g_ent[2];
    slots[1].spawn_id = 2;
    CHECK(sh_ai_park_slot_for(slots, 2, 3, &g_ent[2], 2) == 1);
    CHECK(sh_ai_park_slot_for(slots, 2, 3, &g_ent[1], 1) == 0);
    slots[0].ai = &g_ent[1];
    CHECK(sh_ai_park_slot_for(slots, 2, 3, &gone, 5) == 2);
    CHECK(sh_ai_park_slot_for(slots, 2, 2, &gone, 5) == -1);
    g_ent[1].live = 0;
    CHECK(sh_ai_park_slot_for(slots, 2, 2, &g_ent[1], 6) == 0);
    slots[0].fsm_busy = 1;
    CHECK(sh_ai_park_slot_for(slots, 2, 2, &g_ent[1], 6) == -1);
}

static void test_reclaim(void)
{
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  if self:native_follow_path() then print('native ' .. tostring(self:reclaim())); return end\n"
        "  print('ready ' .. tostring(require('enemy_snapmap').reclaim(self)))\n"
        "end)\n"));
    g_script_ready = 0;
    g_events[0] = 0;
    tick();
    CHECK(g_ent[1].parked && strstr(log_of("aaaaaaaa"), "ready false\n"));
    CHECK(strstr(g_events, "scripted combat park\n"));   /* A direct actor can acquire before its first release. */
    g_script_ready = 1;
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "ready true\n") != NULL);
    g_order.kind = SH_AI_ORDER_PATH;
    g_events[0] = 0;
    tick();
    CHECK(!g_ent[1].parked && strstr(log_of("aaaaaaaa"), "native false\n"));
    CHECK(!strstr(g_events, "scripted combat park\n"));
    g_order.kind = SH_AI_ORDER_NONE;
    g_native_body_busy = 0;
    g_script_ready = 0;
    sh_script_map_end();
}

static void test_release_and_anim_variable(void)
{
    sh_ai_park_slot s;
    const char *log;
    printf("-- release: the engine's own behaviour until the next command; anim_variable by name\n");
    /* the park slot: a parked demon is the script's; released, the engine answers for it; the next park takes it */
    memset(&s, 0, sizeof s);
    s.ai = &s;
    s.spawn_id = 7;
    CHECK(sh_ai_park_drives(&s, 7) == 1);
    CHECK(sh_ai_park_drives(&s, 8) == 0);                      /* another entity in its memory */
    CHECK(sh_ai_park_drives(&s, SH_SCRIPT_SPAWN_ID_NONE) == 0);
    s.pain_until = 1250;
    sh_ai_park_release(&s);
    CHECK(sh_ai_park_drives(&s, 7) == 0 && s.pain_until == 0);  /* IsRunningScript gives the engine's answer */
    sh_ai_park_take(&s);
    CHECK(sh_ai_park_drives(&s, 7) == 1);                       /* the next command parks it again */
    /* through a script: the release, nothing of the script's order left standing, the next command parks again */
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "local n = 0\n"
        "on.think('ai/brute', function(self)\n"
        "  n = n + 1\n"
        "  if n == 1 then self:move_to({ x = 8, y = 0, z = 0 }); self:force_animation_via('idle/idle', 'evade/side') end\n"
        "  if n == 2 then print('released ' .. tostring(self:release())) end\n"
        "  if n == 5 then self:move_to({ x = 5, y = 0, z = 0 }) end\n"
        "  if n == 6 then\n"
        "    self:release(true)\n"
        "    print('var ' .. tostring(self:anim_variable('hangoutIndex', 3)) .. ' ' .. tostring(self:anim_variable('noSuchVar', 1)))\n"
        "  end\n"
        "end)\n"));
    strcpy(g_ent[1].node, "walk/walk");
    tick();                                                     /* the via is forced: parked */
    CHECK(g_ent[1].parked == 1 && strstr(g_events, "ForceAnimState(0,evade/side") != NULL);
    tick();                                                     /* released */
    CHECK(g_ent[1].parked == 0 && strstr(g_events, "scripted combat") == NULL);
    strcpy(g_ent[1].node, "evade/side"); tick();                /* the via plays, then the web leaves it: */
    strcpy(g_ent[1].node, "evade/side_out"); tick();            /* a via left standing would ask its destination */
    CHECK(strstr(g_events, "ChangeAnimState(0,idle/idle") == NULL && g_ent[1].parked == 0);
    tick();                                                     /* the next command parks it again */
    CHECK(g_ent[1].parked == 1);
    tick();
    CHECK(strstr(g_events, "scripted combat") != NULL);
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "released true\n") != NULL);
    CHECK(strstr(log, "var true false\n") != NULL);
    CHECK(!strcmp(g_ent[1].anim_var, "hangoutIndex") && g_ent[1].anim_val == 3.0f);
    {
        const char *rel = strstr(g_events, "release\n");
        CHECK(rel != NULL && strstr(rel, "park\n") != NULL);
        CHECK(rel != NULL && strstr(rel, "ssaction_SetWalkState") != NULL);
    }
    if (g_fail) printf("release log:\n%s\nevents:\n%s", log, g_events);
    sh_script_map_end();
    /* the refusals, and an engine without the calls */
    expect_stop("self:anim_variable(5, 1)", "\"anim_variable\" needs the variable's name (a string), got number");
    expect_stop("self:anim_variable('a b', 1)", "\"anim_variable\": \"a b\" is not a variable name");
    expect_stop("self:anim_variable('hangoutIndex')", "\"anim_variable\" needs");
    /* the API guard: an entity method Snapmap+ does not have stops the mod, also inside pcall */
    expect_stop("pcall(self.fx_condition, self, 'FX_X')", "\"fx_condition\" is not a call of entity handles");
    {
        sh_script_ai_engine bare = g_fake;
        bare.release = NULL;
        bare.anim_variable = NULL;
        sh_script_ai_set_engine(&bare);
        expect_stop("self:release()", "\"release\" is not available in this session");
        expect_stop("self:anim_variable('hangoutIndex', 1)", "\"anim_variable\" is not available in this session");
        sh_script_ai_set_engine(&g_fake);
    }
}

/* The focus guard: an entity at no point of the world, or the demon itself, is never handed to the engine as a focus
 * (it would log "has an NaN focus point!" every frame); the aim focus is cleared and the call answers false. */
static void test_focus_guard(void)
{
    static const float bad[3][3] = { { NAN, 0, 0 }, { 0, INFINITY, 0 }, { 0, 0, 2e19f } };
    const char *log;
    int i;
    printf("-- focus guard: no entity focus at a NaN, infinite or absurd point, none on the demon itself\n");
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  print('focus ' .. tostring(self:focus(ent(2), 'BEST')) .. ' ' .. tostring(self:focus({x = 1, y = 2, z = 3}))\n"
        "        .. ' ' .. tostring(self:focus(nil)) .. ' ' .. tostring(self:focus(self)))\n"
        "end)\n"));
    g_events[0] = 0;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "focus true true true false\n") != NULL);
    CHECK(strstr(log, "\"focus\": the demon itself is no focus for this demon (a zero direction)") != NULL);
    CHECK(strstr(g_events, "1:setFocus(e2,1,1,10)\n") != NULL && strstr(g_events, "setFocus(e1") == NULL);
    sh_script_map_end();
    for (i = 0; i < 3; i++) {
        CHECK(start(
            "api = 1\n"
            "on.think('ai/brute', function(self)\n"
            "  print('bad ' .. tostring(self:focus(ent(2), 'BEST')))\n"
            "  self:aim_at(ent(2))\n"
            "  self:face(ent(2))\n"
            "end)\n"));
        memcpy(g_ent[2].origin, bad[i], sizeof bad[i]);   /* after start, which sets the world up */
        g_events[0] = 0;
        tick();
        log = log_of("aaaaaaaa");
        CHECK(strstr(log, "bad false\n") != NULL);
        /* said once for the entity, though three calls refused it */
        CHECK(strstr(log, "\"focus\": ") != NULL && strstr(log, "is no focus for this demon") != NULL);
        CHECK(strstr(strstr(log, "is no focus for this demon") + 1, "is no focus for this demon") == NULL);
        CHECK(strstr(g_events, "setFocus") == NULL && strstr(g_events, "1:clearAimFocus()\n") != NULL);
        if (g_fail) printf("focus guard events:\n%s", g_events);
        sh_script_map_end();
    }
}

static void test_relations(void)
{
    const char *log;
    printf("-- relations: the engine's social relations, by name, with the awareness of each\n");
    CHECK(!strcmp(sh_ai_respect_name(0), "min") && !strcmp(sh_ai_respect_name(3), "peer") && sh_ai_respect_name(7) == NULL);
    CHECK(!strcmp(sh_ai_emotion_name(4), "destroy_at_all_costs") && !strcmp(sh_ai_emotion_name(14), "max"));
    CHECK(sh_ai_emotion_name(15) == NULL && sh_ai_emotion_name(-1) == NULL);
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  local r = self:relations()\n"
        "  local out = {}\n"
        "  for i, x in ipairs(r) do\n"
        "    assert((i == 1 and x.life == 3) or (i == 2 and x.life == nil))\n"
        "    out[#out + 1] = string.format('%d:%s/%s/%s/%s', i, x.respect, x.emotion, x.awareness, tostring(x.unlimited))\n"
        "  end\n"
        "  print('rel ' .. #r .. ' ' .. table.concat(out, ' ') .. ' ' .. tostring(r[1].entity == ent(2)))\n"
        "end)\n"));
    g_ent[4].live = 0;                                          /* its row's entity is gone */
    g_ent[1].awareness = 3;
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "rel 2 1:minion/hate/confirmed/true 2:peer/neutral/confirmed/nil true\n") != NULL);
    g_rel_unreadable = 1;
    sh_script_map_end();
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self) print('none ' .. tostring(self:relations())) end)\n"));
    tick();
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "none nil\n") != NULL);
    if (g_fail) printf("relations log:\n%s", log);
    sh_script_map_end();
    g_rel_unreadable = 0;
    /* the off-limits flag: the player marked, a demon not, a prop no actor */
    CHECK(start(
        "api = 1\n"
        "on.think('ai/brute', function(self)\n"
        "  print('off ' .. tostring(ent(2):off_limits()) .. ' ' .. tostring(self:off_limits()) .. ' ' .. tostring(ent(3):off_limits()))\n"
        "end)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "off true false nil\n") != NULL);
    sh_script_map_end();
    {
        uint8_t getter[8] = { 0x0F, 0xB6, 0x81, 0x08, 0x94, 0x00, 0x00, 0xC3 }, other[8] = { 0x0F, 0xB6, 0x81, 0x09, 0x94, 0x00, 0x00, 0xC3 };
        CHECK(sh_ai_off_limits_getter(getter) && !sh_ai_off_limits_getter(other));
    }
    {
        sh_script_ai_engine bare = g_fake;
        bare.relations = NULL;
        bare.off_limits = NULL;
        sh_script_ai_set_engine(&bare);
        expect_stop("self:relations()", "\"relations\" is not available in this session");
        expect_stop("self:off_limits()", "\"off_limits\" is not available in this session");
        sh_script_ai_set_engine(&g_fake);
    }
}

typedef struct { const char *name, *selector; } path_data;
typedef struct {
    const void *const *vtable;
    const char *type;
    const path_data *data;
    const void *linked;
} path_state;
typedef struct {
    unsigned char pad[SH_AI_FSM_STATES - sizeof(void *)];
    void *manager;
    const path_state **states;
    int count;
} path_fsm;
typedef struct { const void *const *vtable; const char *name; const path_fsm *child; } path_manager;

static const char *const *path_type(const path_state *state) { return &state->type; }
static const path_fsm *path_find(const path_manager *manager, const char *name)
{
    return !_stricmp(name, manager->name) ? manager->child : NULL;
}

static void test_native_path_child(void)
{
    const void *type_vtable[] = { path_type };
    const void *manager_vtable[SH_AI_FSM_FIND_CHILD_SLOT / sizeof(void *) + 1] = { 0 };
    path_data check_data = { "ac_snapmap_check" }, branch_data = { "behaviors_snapmap", "FSM_SnapMap" };
    path_data follow_data = { "sm_force_followPath" }, done_data = { "idAIStateDone" };
    path_state check = { type_vtable, "idShared_Passthrough_Immediate", &check_data };
    path_state branch = { type_vtable, "idShared_ExecuteChildFSM", &branch_data };
    path_state follow = { type_vtable, "idSnapMap_ForceFollowPath", &follow_data };
    path_state done = { type_vtable, "idAIStateDone", &done_data };
    const path_state *parent_states[] = { &check, &branch }, *child_states[] = { &done, &follow };
    path_fsm child = { { 0 }, NULL, child_states, 2 }, unrelated = child;
    path_manager manager = { manager_vtable, "FSM_snapMap", &child };
    path_fsm alert = { { 0 }, &manager, parent_states, 2 };
    sh_ai_path_fields fields = { offsetof(path_state, data), offsetof(path_data, name), offsetof(path_fsm, manager),
                                 offsetof(path_data, selector), offsetof(path_state, linked) };
    manager_vtable[SH_AI_FSM_FIND_CHILD_SLOT / sizeof(void *)] = path_find;
    CHECK(sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields)); /* Idle stock child. */
    branch.linked = &child;
    CHECK(sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields)); /* Bound stock child. */
    branch.linked = &unrelated;
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    branch.linked = NULL;
    branch_data.selector = "another FSM";
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    manager.name = branch_data.selector; /* A differently named, genuinely selected child. */
    CHECK(sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    branch_data.selector = "";
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    branch_data.selector = manager.name;
    follow.type = "idShared_Default";
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    follow.type = "idSnapMap_ForceFollowPath";
    child.count = 1;
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    child.count = 2;
    branch.type = "idShared_Default";
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    branch.type = "idShared_ExecuteChildFSM";
    check_data.name = "unrelated";
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
    check_data.name = "ac_snapmap_check";
    manager.child = NULL;
    CHECK(!sh_ai_fsm_has_native_path((const uint8_t *)&alert, &fields));
}

static void test_client_realm_ai_presentation(void)
{
    const char *log;
    printf("-- client realm: destructible + enemy.bind no-op cleanly; wound_hides & wound_effect run on client\n");
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_events[0] = 0;
    CHECK(start(
        "api = 1\n"
        "assert(ai.destructible('breakable/tyrant/chest', { pieces = { { preset = 1 } } }) == true)\n"
        "require('enemy').bind('ai/brute', {\n"
        "  bind = function(def) assert(ai.destructible(def, { pieces = { { preset = 1 } } }) == true) end,\n"
        "  spawn = function() error('server spawn must not fire on client') end,\n"
        "  think = function() error('server think must not fire on client') end,\n"
        "})\n"
        "local d = ent(1)\n"
        "assert(d:wound_hides('wounds/brute/chest', { 'body$2@chest' }) == true)\n"
        "assert(d:wound_effect('wounds/brute/chest', 'FX_CINEMATIC_4') == true)\n"
        "local ok, err = pcall(function() d:move_to({ x = 1, y = 2, z = 3 }) end)\n"
        "assert(not ok and string.find(tostring(err), '\"move_to\" runs on the host; this peer is a client', 1, true))\n"
        "print('client_ai_ok')\n"));
    tick();
    CHECK(sh_script_status("aaaaaaaa") == SH_SCRIPT_RUNNING);
    log = log_of("aaaaaaaa");
    CHECK(strstr(log, "client_ai_ok\n") != NULL);
    CHECK(strstr(g_events, "destructible\n") == NULL);
    CHECK(strstr(g_events, "wound_hides mods/aaaaaaaa/wounds/brute/chest: body$2@chest\n") != NULL);
    CHECK(strstr(g_events, "wound_effect 1 mods/aaaaaaaa/wounds/brute/chest FX_CINEMATIC_4\n") != NULL);
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

int main(int argc, char **argv)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ai_anim", t_ai_anim);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "pain", no_state);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "sync_partner", no_state);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "get", no_state);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "team", no_state);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "class", no_state);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "run_event", no_state);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "alive", live_target);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "disposition", hostile_target);
    CHECK(sh_script_ai_register() == 79);
    sh_script_ai_set_engine(&g_fake);
    sh_script_api_set_engine(&g_common);
    sh_script_api_register();
    sh_script_handles_set_resolver(fake_resolve);

    CHECK(start("api = 1\nprint(ai.manager()==nil)\n"));
    tick();
    CHECK(strstr(log_of("aaaaaaaa"), "true"));
    sh_script_map_end();

    test_catalogue(argc > 1 ? argv[1] : "fixtures\\scripts\\event_registry_13954591.txt");
    test_args();
    test_native_path_child();
    test_move_state();
    test_park_slot_lifetime();
    test_reclaim();
    test_geometry();
    test_commands();
    test_move_done_and_follow();
    test_vertical_point_arrival();
    test_flight_controller();
    test_flight_area();
    test_entity_pursuit_waits_for_native_completion();
    test_pursuit_action_context();
    test_queries();
    test_refusals();
    test_long_tag_names();
    test_turn_done();
    test_removed_and_unavailable();
    test_brain_pure();
    test_compositions();
    test_long_path();
    test_shared_path_reads();
    test_weapon_hands();
    test_face_travel();
    test_sight_against_a_wall();
    test_brain_calls();
    test_snapmap_order();
    test_stationary_enemy_native_path();
    test_release_and_anim_variable();
    test_scripted_combat_marker();
    test_relations();
    test_focus_guard();
    test_brain_refusals();
    test_fire_calls();
    test_fire_refusals();
    test_wound_callback();
    test_lasers_and_rear_feet();
    test_enemy_weapon_sdk();
    test_anim_force_via();
    test_orders_around_a_step();
    test_a_spawned_demon_gets_its_gore();
    test_pain_records();
    test_pain_stub();
    test_posed_legs();
    test_fk_reference_pose();
    test_eternal_interrupts();
    test_destructible();
    test_wound_damage_counts();
    test_client_realm_ai_presentation();
    files_clear();
    CHECK(sh_script_bytes_in_use() == 0);
    printf(g_fail ? "script_api_ai_test: FAILED\n" : "script_api_ai_test: ok\n");
    return g_fail;
}
