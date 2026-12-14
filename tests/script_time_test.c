/* script_time_test.c -- offline pure-C unit tests for Phase 2 Lane K1:
 *   1. Native idGameTimeManagerLocal slow-motion & time_scale API:
 *      - game.time_scale() read / game.set_time_scale(scale) immediate write
 *      - game.start_slow_motion(scale, { ease_in, duration, ease_out })
 *      - game.stop_slow_motion() smooth exit & game.stop_slow_motion(true) immediate snap
 *      - argument refusal checks (<= 0, > 10, negative ramps, bad types)
 *      - mandatory map_end teardown (sh_script_map_end() -> sh_script_time_reset())
 *   2. The world kit with typed light, body and FX fixtures, native event
 *      filters and contact handlers, initial overlaps and timer teardown. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/physics/physics.h"
#include "script/script_policy.h"
#include "script/api/player/script_api_player.h"
#include "script/script_api_game.h"
#include "script/script_api_reflect.h"
#include "script/script_event_bus.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

typedef struct fake_ent {
    uint32_t    id;
    int         alive;
    int         kind;
    const char *cls;
    const char *def;
    float       pos[3];
    float       mins[3];
    float       maxs[3];
    float       vel[3];
    float       ang_vel[3];
    float       impulse[3];
    float       color[3];
    float       point[3];
    float       light_intensity;
    uint8_t     start_on;
    float       light_radius[3];
    int         light_on_calls, light_off_calls;
    float       last_fade_in, last_fade_out;
    int         ragdoll_calls;
    int         visible;
    int         activate_calls, trigger_calls, open_calls, close_calls;
    void       *last_activator;
    float       move_target[3], move_dur;
    int         fx_started, fx_stopped;
} fake_ent;

/* Indices: 0=player, 1=light, 2=crate, 3=door, 4=imp */
static fake_ent g_ents[5];

/* Fake idGameTimeManagerLocal state */
static float g_time_scale = 1.0f;
static int   g_in_slowmo = 0;
static float g_slowmo_ease_in = 0.0f;
static float g_slowmo_dur = 0.0f;
static float g_slowmo_ease_out = 0.0f;
static int   g_time_set_calls = 0;
static int   g_slowmo_start_calls = 0;
static int   g_slowmo_exit_calls = 0;
static int   g_time_reset_calls = 0;

static void reset_time_fake(void)
{
    g_time_scale = 1.0f;
    g_in_slowmo = 0;
    g_slowmo_ease_in = g_slowmo_dur = g_slowmo_ease_out = 0.0f;
    g_time_set_calls = g_slowmo_start_calls = g_slowmo_exit_calls = g_time_reset_calls = 0;
}

static int f_time_get_scale(float *out) { *out = g_time_scale; return 1; }
static int f_time_set_scale(float s)
{
    g_time_scale = s;
    g_in_slowmo = (s != 1.0f);
    g_time_set_calls++;
    return 1;
}
static int f_time_start_slowmo(float scale, float ease_in, float dur, float ease_out)
{
    g_time_scale = scale;
    g_slowmo_ease_in = ease_in;
    g_slowmo_dur = dur;
    g_slowmo_ease_out = ease_out;
    g_in_slowmo = 1;
    g_slowmo_start_calls++;
    return 1;
}
static int f_time_exit_slowmo(void)
{
    g_in_slowmo = 0;
    if (g_slowmo_ease_out == 0.0f) g_time_scale = 1.0f;
    g_slowmo_exit_calls++;
    return 1;
}
static int f_time_reset(void)
{
    g_time_scale = 1.0f;
    g_in_slowmo = 0;
    g_slowmo_dur = 0.0f;
    g_slowmo_ease_out = 0.0f;
    g_time_reset_calls++;
    return 1;
}

/* Fake entity / spatial / event engine */
static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 5; i++) if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}
static uint32_t f_spawn_id(void *ent) { return ent ? ((fake_ent *)ent)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_slots(void) { return 5; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 5 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { return ent ? ((fake_ent *)ent)->kind : SH_SCRIPT_KIND_GONE; }
static int f_origin(void *ent, float out[3]) { memcpy(out, ((fake_ent *)ent)->pos, 12); return 1; }
static const char *f_class_name(void *ent) { return ent ? ((fake_ent *)ent)->cls : NULL; }
static int f_is_class(void *ent, const char *cls)
{
    const char *own = ent ? ((fake_ent *)ent)->cls : NULL;
    if (!own || !cls) return 0;
    if (!_stricmp(own, cls) || !_stricmp(cls, "idEntity")) return 1;
    if (!_stricmp(own, "idSnapMapGameEntity_Light") && !_stricmp(cls, "idLight")) return 1;
    return 0;
}
static int f_def_name(void *ent, char *out, size_t cap)
{
    const char *d = ent ? ((fake_ent *)ent)->def : NULL;
    if (!d) return 0;
    strncpy_s(out, cap, d, _TRUNCATE);
    return 1;
}
static int f_game_time_ms(int *ms) { *ms = 1000; return 1; }

static int aabb_overlap(const float a0[3], const float a1[3], const float b0[3], const float b1[3])
{
    int k;
    for (k = 0; k < 3; k++) if (a1[k] < b0[k] || a0[k] > b1[k]) return 0;
    return 1;
}

static int f_touching_bounds(const float mins[3], const float maxs[3], uint32_t mask,
                             sh_script_bounds_hit *out, int max_hits)
{
    int i, n = 0;
    (void)mask;
    for (i = 0; i < 5 && n < max_hits; i++) {
        if (!g_ents[i].alive) continue;
        if (aabb_overlap(mins, maxs, g_ents[i].mins, g_ents[i].maxs)) {
            out[n].spawn_id = g_ents[i].id;
            memcpy(out[n].mins, g_ents[i].mins, 12);
            memcpy(out[n].maxs, g_ents[i].maxs, 12);
            n++;
        }
    }
    return n;
}

/* Engine event table for script_api_game.c (run_event) and script_event_bus.c (on.event) */
static sh_evbus_def g_evdefs[32];
static int g_nevdefs = 0;

static void add_evdef(uint32_t num, const char *name, const char *fmt)
{
    sh_evbus_def *d = &g_evdefs[g_nevdefs++];
    memset(d, 0, sizeof *d);
    d->name = name;
    d->format_spec = fmt;
    d->numargs = (int32_t)strlen(fmt);
    d->eventnum = num;
}

static sh_evbus_def *find_evdef(const char *name)
{
    int i;
    for (i = 0; i < g_nevdefs; i++)
        if (!_stricmp(g_evdefs[i].name, name)) return &g_evdefs[i];
    return NULL;
}

static int f_event_format(const char *name, char *fmt, size_t cap)
{
    sh_evbus_def *d = find_evdef(name);
    if (!d) return 0;
    strncpy_s(fmt, cap, d->format_spec, _TRUNCATE);
    return 1;
}

static int f_evbus_resolve(const char *name, uint32_t *evnum, const char **canon)
{
    sh_evbus_def *d = find_evdef(name);
    if (!d) return 0;
    if (evnum) *evnum = d->eventnum;
    if (canon) *canon = d->name;
    return 1;
}

static int f_event(void *ent, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int post)
{
    fake_ent *f = (fake_ent *)ent;
    (void)post;
    if (!f || !name) return 0;
    (void)ret;
    if (!strcmp(name, "fadeInLight") && n == 1) { f->light_on_calls++; f->last_fade_in = args[0].f; return 1; }
    if (!strcmp(name, "fadeOutLight") && n == 1) { f->light_off_calls++; f->last_fade_out = args[0].f; return 1; }
    if (!strcmp(name, "setLinearVelocity") && n == 1) { memcpy(f->vel, args[0].v, 12); return 1; }
    if (!strcmp(name, "startRagdoll")) { f->ragdoll_calls++; return 1; }
    if (!strcmp(name, "activate") && n == 1) { f->activate_calls++; f->last_activator = args[0].p; return 1; }
    if (!strcmp(name, "activateTargets") && n == 1) { f->trigger_calls++; f->last_activator = args[0].p; return 1; }
    if (!strcmp(name, "open") && n == 1) { f->open_calls++; f->last_activator = args[0].p; return 1; }
    if (!strcmp(name, "close") && n == 1) { f->close_calls++; f->last_activator = args[0].p; return 1; }
    if (!strcmp(name, "moveToPos") && n == 1) { memcpy(f->move_target, args[0].v, 12); f->move_dur = 0.0f; return 1; }
    if (!strcmp(name, "moveToPosOverTime") && n == 4) { memcpy(f->move_target, args[0].v, 12); f->move_dur = args[1].f; return 1; }
    if (!strcmp(name, "show")) { f->visible = 1; return 1; }
    if (!strcmp(name, "hide")) { f->visible = 0; return 1; }
    return 0;
}

/* Fake player physics impulse/velocity */
static int p_get_vel(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->vel, 12); return 1; }
static int p_set_vel(void *e, const float v[3]) { memcpy(((fake_ent *)e)->vel, v, 12); return 1; }
static int p_add_imp(void *e, const float v[3], int body, const float *point)
{
    (void)body; (void)point;
    fake_ent *f = (fake_ent *)e;
    f->impulse[0] += v[0]; f->impulse[1] += v[1]; f->impulse[2] += v[2];
    return 1;
}

/* This host has no renderer or articulated body. Model their typed calls
 * without allowing the corresponding legacy events in the test policy. */
static fake_ent *receiver(lua_State *L)
{
    return (fake_ent *)sh_script_api_entity(L, 1, "world", NULL);
}
static int success(lua_State *L) { lua_pushboolean(L, 1); return 1; }
static int l_color(lua_State *L)
{
    fake_ent *f = receiver(L);
    for (int i = 0; i < 3; ++i) {
        lua_rawgeti(L, 2, i+1);
        f->color[i] = (float)luaL_checknumber(L, -1);
        lua_pop(L, 1);
    }
    return success(L);
}
static int l_power(lua_State *L)
{
    receiver(L)->light_intensity = (float)luaL_checknumber(L, 2);
    return success(L);
}
static int l_radius(lua_State *L)
{
    float *radius = receiver(L)->light_radius;
    if (lua_istable(L, 2)) sh_script_api_check_vec(L, 2, "set_radius", "radius", radius);
    else radius[0] = radius[1] = radius[2] = (float)luaL_checknumber(L, 2);
    return success(L);
}
static int l_is_on(lua_State *L) { lua_pushboolean(L, receiver(L)->start_on); return 1; }
static int l_on(lua_State *L)
{
    fake_ent *f = receiver(L);
    f->start_on = (uint8_t)lua_toboolean(L, 2);
    if (f->start_on) f->light_on_calls++;
    else f->light_off_calls++;
    return success(L);
}
static int l_impulse(lua_State *L)
{
    fake_ent *f = receiver(L);
    sh_script_api_check_vec(L, 2, "apply_impulse", "impulse", f->impulse);
    sh_script_api_check_vec(L, 3, "apply_impulse", "point", f->point);
    return success(L);
}
static int l_body(lua_State *L) { lua_pushvalue(L, 1); return 1; }
static int l_spin(lua_State *L)
{
    sh_script_api_check_vec(L, 2, "set_angular_velocity", "velocity", receiver(L)->ang_vel);
    return success(L);
}
static int l_start_fx(lua_State *L) { receiver(L)->fx_started = (int)luaL_checkinteger(L, 2); return success(L); }
static int l_stop_fx(lua_State *L) { receiver(L)->fx_stopped = (int)luaL_checkinteger(L, 2); return success(L); }

static int g_evbus_orig_calls = 0;
static void *fake_evbus_orig(void *self, void *retbuf, const void *ev, const void *args)
{
    (void)self; (void)ev; (void)args;
    g_evbus_orig_calls++;
    return retbuf;
}

static int l_test_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= 5 || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, &g_ents[idx]);
    return 1;
}

static const char *g_src = NULL;
static int src_list(void *c, const char *s, sh_script_file_fn fn, void *fc) { (void)c; (void)s; fn(fc, "main.lua"); return 1; }
static int src_read(void *c, const char *s, const char *r, char **out, size_t *len)
{
    (void)c; (void)s;
    if (!g_src || strcmp(r, "main.lua")) return 0;
    *out = _strdup(g_src); *len = strlen(g_src);
    return 1;
}
static void src_rel(void *c, char *p) { (void)c; free(p); }
static const sh_script_source g_source = { NULL, src_list, src_read, src_rel };

static void set_ent_pos(fake_ent *e, float x, float y, float z, float half)
{
    e->pos[0] = x; e->pos[1] = y; e->pos[2] = z;
    e->mins[0] = x - half; e->mins[1] = y - half; e->mins[2] = z - half;
    e->maxs[0] = x + half; e->maxs[1] = y + half; e->maxs[2] = z + half;
}

static void reset_entities(void)
{
    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 1; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].cls = "idPlayer";                  g_ents[0].def = "player/sp";
    g_ents[1].id = 2; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_OTHER;  g_ents[1].cls = "idSnapMapGameEntity_Light"; g_ents[1].def = "snapmaps/light/user_dynamic_point";
    g_ents[2].id = 3; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_OTHER;  g_ents[2].cls = "idProp2";                   g_ents[2].def = "props/crate";
    g_ents[3].id = 4; g_ents[3].alive = 1; g_ents[3].kind = SH_SCRIPT_KIND_OTHER;  g_ents[3].cls = "idDoor";                    g_ents[3].def = "doors/airlock";
    g_ents[4].id = 5; g_ents[4].alive = 1; g_ents[4].kind = SH_SCRIPT_KIND_AI;     g_ents[4].cls = "idAI2";                     g_ents[4].def = "ai/demon/imp";

    g_ents[1].color[0] = 0.2f; g_ents[1].color[1] = 0.4f; g_ents[1].color[2] = 0.8f;
    g_ents[1].light_intensity = 1.0f;
    g_ents[1].start_on = 1;
    g_ents[2].visible = 1;

    set_ent_pos(&g_ents[0], 0, 0, 0, 16);
    set_ent_pos(&g_ents[1], 500, 0, 0, 8);
    set_ent_pos(&g_ents[2], 600, 0, 0, 20);
    set_ent_pos(&g_ents[3], 700, 0, 0, 20);
    set_ent_pos(&g_ents[4], 800, 0, 0, 24);
}

/* ---- Test 1: Native slow-motion, validation & mandatory map_end teardown ---- */
static void test_native_slowmo_and_teardown(void)
{
    sh_script_mod_desc mod = { "k1t1", "K1 Time Test" };
    reset_entities();
    reset_time_fake();

    g_src =
        "api = 1\n"
        "assert(game.frame()==nil and game.tick_rate()==nil and game.frame_time()==nil)\n"
        "assert(game.real_time()==nil and game.is_paused()==nil and not game.set_paused(true))\n"
        "assert(not pcall(game.time_scale,1) and not pcall(game.stop_slow_motion,1))\n"
        "assert(math.abs(game.time_scale() - 1.0) < 0.001)\n"
        "assert(game.set_time_scale(0.5) == true)\n"
        "assert(math.abs(game.time_scale() - 0.5) < 0.001)\n"
        "assert(game.start_slow_motion(0.25, { ease_in = 0.15, duration = 2.5, ease_out = 0.4 }) == true)\n"
        "assert(math.abs(game.time_scale() - 0.25) < 0.001)\n"
        "assert(game.stop_slow_motion() == true)\n"
        "-- Refusal checks\n"
        "local ok = pcall(function() game.set_time_scale(0) end); assert(not ok)\n"
        "ok = pcall(function() game.set_time_scale(-0.5) end); assert(not ok)\n"
        "ok = pcall(function() game.set_time_scale(15) end); assert(not ok)\n"
        "ok = pcall(function() game.start_slow_motion(0.5, { ease_in = -1 }) end); assert(not ok)\n"
        "ok = pcall(function() game.start_slow_motion(0.5, 'bad') end); assert(not ok)\n"
        "ok = pcall(function() game.stop_slow_motion('bad') end); assert(not ok)\n"
        "-- Leave slow-motion active to verify mandatory map_end reset\n"
        "assert(game.start_slow_motion(0.2, { ease_in = 0.1, duration = 10, ease_out = 1.0 }) == true)\n";

    CHECK(sh_script_map_start(&mod, 1, &g_source, 1, 0.0) == 1);
    CHECK(sh_script_status("k1t1") == SH_SCRIPT_RUNNING);
    CHECK(g_time_set_calls == 1);
    CHECK(g_slowmo_start_calls == 2);
    CHECK(g_slowmo_exit_calls == 1);
    CHECK(fabsf(g_time_scale - 0.2f) < 0.001f);
    CHECK(fabsf(g_slowmo_ease_in - 0.1f) < 0.001f);
    CHECK(fabsf(g_slowmo_dur - 10.0f) < 0.001f);
    CHECK(fabsf(g_slowmo_ease_out - 1.0f) < 0.001f);
    CHECK(g_in_slowmo == 1);
    CHECK(g_time_reset_calls == 0);

    /* Mandatory teardown on map_end: slow-mo MUST reset to 1.0 immediately! */
    sh_script_map_end();
    CHECK(g_time_reset_calls == 1);
    CHECK(fabsf(g_time_scale - 1.0f) < 0.001f);
    CHECK(g_in_slowmo == 0);

    /* Explicit game.stop_slow_motion(true) clears dirty flag -> map_end does not redundantly reset */
    reset_time_fake();
    g_src =
        "api = 1\n"
        "assert(game.set_time_scale(0.4) == true)\n"
        "assert(game.stop_slow_motion(true) == true)\n"
        "assert(math.abs(game.time_scale() - 1.0) < 0.001)\n";
    CHECK(sh_script_map_start(&mod, 1, &g_source, 2, 0.0) == 1);
    CHECK(sh_script_status("k1t1") == SH_SCRIPT_RUNNING);
    CHECK(g_time_reset_calls == 1);
    sh_script_map_end();
    CHECK(g_time_reset_calls == 1);
}

/* ---- Test 2: require("world") kit end-to-end ---- */
static void test_world_lua_kit(void)
{
    sh_script_mod_desc mod = { "k1w1", "K1 World Kit Test" };
    sh_evbus_def *ev_act = find_evdef("activate");
    sh_evbus_def *ev_touch = find_evdef("touch");
    sh_evbus_arg args[2], ret;

    reset_entities();
    reset_time_fake();
    set_ent_pos(&g_ents[3], 0, 0, 0, 20);
    g_evbus_orig_calls = 0;

    g_src =
        "api = 1\n"
        "local world = require('world')\n"
        "local ply, lamp, crate, door, imp = test_ent(0), test_ent(1), test_ent(2), test_ent(3), test_ent(4)\n"
        "\n"
        "-- 1. Lights\n"
        "world.set_light_color(lamp, 1.0, 0.5, 0.25)\n"
        "world.set_light_intensity(lamp, 3.5)\n"
        "world.set_light_radius(lamp, 256)\n"
        "world.set_light_radius(lamp, 100, 200, 300)\n"
        "assert(world.light_toggle(lamp) == false)\n"   /* startOn=true -> turns off */
        "assert(world.light_toggle(lamp, 0.5) == true)\n" /* turns back on with fadeInLight(0.5) */
        "world.light_off(lamp, 0.25)\n"                   /* fadeOutLight(0.25) */
        "world.light_on(lamp)\n"                          /* instant on */
        "\n"
        "-- 2. Physics & Impulses\n"
        "world.impulse(ply, { x = 10, y = 20, z = 30 })\n"
        "world.impulse(crate, { x = 100, y = 0, z = 450 }, { x = 600, y = 0, z = 0 })\n"
        "world.set_velocity(crate, { x = 50, y = 60, z = 70 })\n"
        "world.set_angular_velocity(crate, { x = 1, y = 2, z = 3 })\n"
        "world.ragdoll(imp)\n"
        "\n"
        "-- 3. Doors, Movers & Triggers\n"
        "world.activate(door, ply)\n"
        "world.trigger(door, ply)\n"
        "world.open(door, ply)\n"
        "world.close(door, ply)\n"
        "world.move_to(crate, { x = 10, y = 20, z = 30 }, 1.5, 0.2, 0.3)\n"
        "world.set_visible(crate, false)\n"
        "assert(crate ~= nil)\n"
        "world.set_visible(crate, true)\n"
        "\n"
        "-- 4. Universal K0 on_activate & on_touch listeners (including suppression!)\n"
        "_G_act_count = 0\n"
        "_G_touch_count = 0\n"
        "local h_act = world.on_activate(door, function(ent, activator, name)\n"
        "    assert(ent == door and activator == ply and name == 'activate')\n"
        "    _G_act_count = _G_act_count + 1\n"
        "    if _G_act_count == 2 then return false end\n" /* suppress 2nd activate */
        "end)\n"
        "local h_touch = world.on_touch(nil, function(ent, toucher, cm_id, name)\n"
        "    assert(ent == door and toucher == ply and cm_id == 7 and name == 'touch')\n"
        "    _G_touch_count = _G_touch_count + 1\n"
        "    if _G_touch_count == 1 then return false end\n"
        "end)\n"
        "\n"
        "-- 5. Spatial queries & volume_watcher (enter / stay / exit + remove)\n"
        "local in_box = world.entities_in_box({ x = 0, y = 0, z = 0 }, { x = 64, y = 64, z = 64 })\n"
        "assert(#in_box == 2 and in_box[1] == ply)\n"
        "local in_sph = world.entities_in_sphere({ x = 0, y = 0, z = 0 }, 100, { filter = function(e) return e == ply end })\n"
        "assert(#in_sph == 1 and in_sph[1] == ply)\n"
        "\n"
        "_G_enters, _G_stays, _G_exits = 0, 0, 0\n"
        "_G_vol = world.volume_watcher(door, { x = 64, y = 64, z = 64 }, {\n"
        "    interval = 0.05,\n"
        "    on_enter = function(e) assert(e == ply); _G_enters = _G_enters + 1 end,\n"
        "    on_stay  = function(e, dt) assert(e == ply and dt >= 0); _G_stays = _G_stays + 1 end,\n"
        "    on_exit  = function(e) assert(e == ply); _G_exits = _G_exits + 1 end,\n"
        "})\n"
        "\n"
        "assert(_G_vol:contains(ply) and _G_enters == 1)\n"
        "-- 6. Slow-mo kit with after() auto-restore\n"
        "local sm1 = world.slow_mo(0.25, 0.2, { ease_in = 0.05, ease_out = 0.0 })\n"
        "assert(sm1.started == true)\n"
        "\n"
        "-- 7. FX numeric condition convenience\n"
        "world.play_fx(imp, 12)\n"
        "world.stop_fx(imp, 12)\n"
        "\n"
        "-- Expose tick verifier via map_end check\n"
        "on.map_end(function()\n"
        "    assert(_G_act_count == 2, 'act=' .. tostring(_G_act_count))\n"
        "    assert(_G_touch_count == 2, 'touch=' .. tostring(_G_touch_count))\n"
        "    assert(_G_enters == 2, 'enters=' .. tostring(_G_enters))\n"
        "    assert(_G_stays >= 1, 'stays=' .. tostring(_G_stays))\n"
        "    _G_vol:remove()\n"
        "    assert(_G_exits == 2, 'exits=' .. tostring(_G_exits))\n"
        "    on.unhook('event', 'activate', h_act)\n"
        "    on.unhook('event', 'touch', h_touch)\n"
        "end)\n";

    CHECK(sh_script_map_start(&mod, 1, &g_source, 7, 0.0) == 1);
    if (sh_script_status("k1w1") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("k1w1");
        printf("STOP LINE (init): %s\n", sl ? sl : "(none)");
        free(sl);
    }
    CHECK(sh_script_status("k1w1") == SH_SCRIPT_RUNNING);

    /* Check Light mutations */
    CHECK(fabsf(g_ents[1].color[0] - 1.0f) < 0.01f && fabsf(g_ents[1].color[1] - 0.5f) < 0.01f && fabsf(g_ents[1].color[2] - 0.25f) < 0.01f);
    CHECK(fabsf(g_ents[1].light_intensity - 3.5f) < 0.01f);
    CHECK(fabsf(g_ents[1].light_radius[0] - 100.0f) < 0.01f && fabsf(g_ents[1].light_radius[1] - 200.0f) < 0.01f && fabsf(g_ents[1].light_radius[2] - 300.0f) < 0.01f);
    CHECK(g_ents[1].light_on_calls == 2 && g_ents[1].light_off_calls == 2);
    CHECK(fabsf(g_ents[1].last_fade_in - 0.5f) < 0.01f && fabsf(g_ents[1].last_fade_out - 0.25f) < 0.01f);

    /* Check Physics & Impulses */
    CHECK(fabsf(g_ents[2].point[0] - 600.0f) < 0.01f);
    CHECK(fabsf(g_ents[0].impulse[0] - 10.0f) < 0.01f && fabsf(g_ents[0].impulse[2] - 30.0f) < 0.01f);
    CHECK(fabsf(g_ents[2].impulse[0] - 100.0f) < 0.01f && fabsf(g_ents[2].impulse[2] - 450.0f) < 0.01f);
    CHECK(fabsf(g_ents[2].vel[0] - 50.0f) < 0.01f && fabsf(g_ents[2].vel[1] - 60.0f) < 0.01f && fabsf(g_ents[2].vel[2] - 70.0f) < 0.01f);
    CHECK(fabsf(g_ents[2].ang_vel[0] - 1.0f) < 0.01f && fabsf(g_ents[2].ang_vel[2] - 3.0f) < 0.01f);
    CHECK(g_ents[4].ragdoll_calls == 1);

    /* Check Doors, Movers, Triggers, Visibility, FX */
    CHECK(g_ents[3].activate_calls == 1 && g_ents[3].trigger_calls == 1 && g_ents[3].open_calls == 1 && g_ents[3].close_calls == 1);
    CHECK(g_ents[3].last_activator == &g_ents[0]);
    CHECK(fabsf(g_ents[2].move_target[0] - 10.0f) < 0.01f && fabsf(g_ents[2].move_dur - 1.5f) < 0.01f);
    CHECK(g_ents[2].visible == 1);
    CHECK(g_ents[4].fx_started == 12 && g_ents[4].fx_stopped == 12);

    /* Check K0 world.on_activate & world.on_touch dispatch + suppression */
    memset(args, 0, sizeof args);
    args[0].type = 'e'; args[0].value = g_ents[0].id;
    sh_script_event_bus_intercept(&g_ents[3], &ret, ev_act, args, fake_evbus_orig);
    CHECK(g_evbus_orig_calls == 1); /* 1st activate passed through */
    sh_script_event_bus_intercept(&g_ents[3], &ret, ev_act, args, fake_evbus_orig);
    CHECK(g_evbus_orig_calls == 1); /* 2nd activate suppressed (return false)! */

    args[0].type = 'e'; args[0].value = g_ents[0].id;
    args[1].type = 'i'; { int32_t cm = 7; memcpy(&args[1].value, &cm, 4); }
    sh_script_event_bus_intercept(&g_ents[3], &ret, ev_touch, args, fake_evbus_orig);
    CHECK(g_evbus_orig_calls == 1); /* touch suppressed (return false)! */

    /* Check volume_watcher enter -> stay -> exit -> re-enter -> exit, plus slow_mo after() auto-restore */
    CHECK(g_in_slowmo == 1 && fabsf(g_time_scale - 0.25f) < 0.001f);
    sh_script_tick(0.06, 0.06); /* stay callback visits the seeded player */
    set_ent_pos(&g_ents[0], 300, 0, 0, 16);
    sh_script_event_bus_intercept(&g_ents[3], &ret, find_evdef("untouch"), args, fake_evbus_orig);
    set_ent_pos(&g_ents[0], 0, 0, 0, 16);
    sh_script_event_bus_intercept(&g_ents[3], &ret, ev_touch, args, fake_evbus_orig);
    set_ent_pos(&g_ents[0], 300, 0, 0, 16);
    sh_script_event_bus_intercept(&g_ents[3], &ret, find_evdef("untouch"), args, fake_evbus_orig);
    sh_script_tick(0.24, 0.18);
    CHECK(g_slowmo_exit_calls == 1 && g_in_slowmo == 0 && fabsf(g_time_scale - 1.0f) < 0.001f);

    CHECK(sh_script_status("k1w1") == SH_SCRIPT_RUNNING);
    sh_script_map_end();
    if (sh_script_status("k1w1") == SH_SCRIPT_STOPPED) {
        char *sl = sh_script_stop_line_dup("k1w1");
        printf("STOP LINE (end): %s\n", sl ? sl : "(none)");
        free(sl);
        g_fail = 1;
    }
    CHECK(!sh_script_event_bus_active());
    CHECK(g_time_reset_calls >= 1);
    CHECK(fabsf(g_time_scale - 1.0f) < 0.001f);
    CHECK(sh_script_bytes_in_use() == 0);
}

/* ---- Test 3: world.volume_watcher remove() exit cleanup & world.reset_time() ---- */
static void test_volume_remove_and_reset_time(void)
{
    sh_script_mod_desc mod = { "k1w2", "K1 Volume/Reset Test" };
    reset_entities();
    reset_time_fake();

    g_src =
        "api = 1\n"
        "local world = require('world')\n"
        "local ply = test_ent(0)\n"
        "local exits = 0\n"
        "local vol = world.volume_watcher({ x = 0, y = 0, z = 0 }, { x = 64, y = 64, z = 64 }, {\n"
        "    on_exit = function(e) assert(e == ply); exits = exits + 1 end,\n"
        "})\n"
        "assert(vol:contains(ply))\n"
        "vol:step()\n"
        "assert(vol:contains(ply) == true and #vol:inside() == 1)\n"
        "vol:remove()\n"
        "assert(exits == 1 and vol:contains(ply) == false and #vol:inside() == 0)\n"
        "\n"
        "-- Overlapping slow_mo cancels previous timer, and reset_time() snaps to 1.0\n"
        "world.slow_mo(0.25, 0.05)\n"
        "world.slow_mo(0.5, 5.0)\n"
        "assert(math.abs(world.time_scale() - 0.5) < 0.001)\n"
        "after(0.1, function()\n"
        "    -- Earlier 0.05s timer must have been cancelled, so scale is still 0.5!\n"
        "    assert(math.abs(world.time_scale() - 0.5) < 0.001)\n"
        "    assert(world.reset_time() == true)\n"
        "    assert(math.abs(world.time_scale() - 1.0) < 0.001)\n"
        "end)\n";

    CHECK(sh_script_map_start(&mod, 1, &g_source, 9, 0.0) == 1);
    CHECK(sh_script_status("k1w2") == SH_SCRIPT_RUNNING);
    sh_script_tick(0.06, 0.06);
    CHECK(fabsf(g_time_scale - 0.5f) < 0.001f);
    CHECK(g_slowmo_exit_calls == 0);
    sh_script_tick(0.12, 0.06);
    CHECK(sh_script_status("k1w2") == SH_SCRIPT_RUNNING);
    CHECK(fabsf(g_time_scale - 1.0f) < 0.001f);
    CHECK(g_time_reset_calls == 1);
    sh_script_map_end();
    CHECK(sh_script_bytes_in_use() == 0);
}

int main(void)
{
    static const sh_api_event_policy events[] = {
        { "activate", SH_API_CALL_BOTH, 1, 1 },
        { "activateTargets", SH_API_CALL_BOTH, 1, 1 },
        { "close", SH_API_CALL_BOTH, 1, 1 },
        { "fadeInLight", SH_API_CALL_BOTH, 1, 1 },
        { "fadeOutLight", SH_API_CALL_BOTH, 1, 1 },
        { "hide", SH_API_CALL_BOTH, 1, 1 },
        { "moveToPos", SH_API_CALL_BOTH, 1, 1 },
        { "moveToPosOverTime", SH_API_CALL_BOTH, 1, 1 },
        { "open", SH_API_CALL_BOTH, 1, 1 },
        { "setLinearVelocity", SH_API_CALL_BOTH, 1, 1 },
        { "show", SH_API_CALL_BOTH, 1, 1 },
        { "startRagdoll", SH_API_CALL_BOTH, 1, 1 },
        { "touch", SH_API_CALL_BOTH, 1, 1 },
        { "untouch", SH_API_CALL_NONE, 1, 0 },
    };
    sh_policy_override(SH_POLICY_EVENT, events, sizeof events / sizeof *events);

    sh_script_engine eng;
    sh_script_player_engine peng;
    sh_script_event_bus_ops ebops;
    sh_script_game_ops gops;

    add_evdef(17, "fadeInLight", "f");
    add_evdef(18, "fadeOutLight", "f");
    add_evdef(20, "setLinearVelocity", "v");
    add_evdef(22, "startRagdoll", "");
    add_evdef(23, "activate", "e");
    add_evdef(24, "activateTargets", "e");
    add_evdef(25, "open", "e");
    add_evdef(26, "close", "e");
    add_evdef(27, "moveToPos", "v");
    add_evdef(28, "moveToPosOverTime", "vfff");
    add_evdef(29, "show", "");
    add_evdef(30, "hide", "");
    add_evdef(31, "touch", "ei");
    add_evdef(32, "untouch", "ei");

    memset(&eng, 0, sizeof eng);
    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    eng.kind = f_kind;
    eng.origin = f_origin;
    eng.def_name = f_def_name;
    eng.event = f_event;
    eng.event_format = f_event_format;
    eng.game_time_ms = f_game_time_ms;
    eng.is_class = f_is_class;
    eng.class_name = f_class_name;
    eng.touching_bounds = f_touching_bounds;
    eng.time_get_scale = f_time_get_scale;
    eng.time_set_scale = f_time_set_scale;
    eng.time_start_slowmo = f_time_start_slowmo;
    eng.time_exit_slowmo = f_time_exit_slowmo;
    eng.time_reset = f_time_reset;

    memset(&peng, 0, sizeof peng);
    peng.get_velocity = p_get_vel;
    peng.set_velocity = p_set_vel;
    peng.add_impulse = p_add_imp;

    memset(&ebops, 0, sizeof ebops);
    ebops.resolve_event = f_evbus_resolve;

    memset(&gops, 0, sizeof gops);

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_register();
    ph_register_math();
    sh_script_player_set_engine(&peng);
    sh_script_player_register();
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_color", l_color);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_intensity", l_power);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_radius", l_radius);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "is_on", l_is_on);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_on", l_on);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "apply_impulse", l_impulse);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "physics_body", l_body);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_angular_velocity", l_spin);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "start_fx", l_start_fx);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "stop_fx", l_stop_fx);
    sh_script_api_reflect_register();
    sh_script_api_game_set(&gops);
    sh_script_api_game_register();
    sh_script_event_bus_set_ops(&ebops);
    sh_script_event_bus_register();
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "test_ent", l_test_ent);

    /* Commands from the animation system can run without a Lua subscriber. */
    {
        sh_script_mod_desc mod = { "k1t1", "Frame time test" };
        sh_evbus_arg ret = {0};
        add_evdef(34, "ae_cameraTimeScale", "4f");
        reset_entities();
        reset_time_fake();
        g_src = "api = 1\n";
        CHECK(sh_script_map_start(&mod, 1, &g_source, 3, 0.0) == 1);
        sh_script_tick(0.0, 0.0);
        sh_script_event_bus_intercept(&g_ents[0], &ret, find_evdef("ae_cameraTimeScale"), NULL, fake_evbus_orig);
        g_time_scale = 0.25f;
        sh_script_map_end();
        CHECK(g_time_reset_calls == 1 && g_time_scale == 1.0f);
    }
    test_native_slowmo_and_teardown();
    test_world_lua_kit();
    test_volume_remove_and_reset_time();

    if (g_fail) return 1;
    printf("script_time_test: ok\n");
    return 0;
}
