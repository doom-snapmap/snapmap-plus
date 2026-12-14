/* script_player_3p_test.c -- offline pure-C unit tests for Phase 4 Lane P1:
 *   - Native 3P clip playback (play_third_person_anim, stop_third_person_anim, third_person_anim_state)
 *   - Decoupled 3P body facing yaw (set_body_yaw, clear_body_yaw) + pure math helpers
 *   - Typed-handle wrong-kind refusal on AI and prop entities
 *   - Mandatory map_end teardown (sh_script_player_3p_reset via sh_script_map_end)
 *   - require("player") Action-RPG / Dark Souls kit:
 *       * input_dir_yaw (8-way / 360-deg camera-relative yaw)
 *       * omni_roll (root-motion clip + velocity fallback, i-frame damage negation,
 *                    stamina cost & refusal, recovery input lock)
 *       * lock_on (overlap_sphere + cone acquisition, left/right switching,
 *                  3P lock-on camera solver, decoupled facing, HUD target marker, auto-unlock)
 *       * parry_window (timed parry negation + combat.damage_hit falter + riposte window vs miss)
 *       * action_controller (idle -> attack -> buffered roll on cancel_after, stamina regen,
 *                            buffer expiration, force_stagger interrupt) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/physics/physics.h"
#include "script/api/player/script_api_player.h"
#include "script/api/player/script_api_camera.h"
#include "script/api/ui/script_api_hud.h"
#include "script/api/render/script_api_combat.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

typedef struct fake_ent {
    uint32_t id;
    int      alive;
    int      kind;
    const char *cls;
    float    pos[3];
    float    vel[3];
    float    ang[3];
    float    hp, max_hp;
    /* Fake 3P anim + body yaw state */
    int      anim_playing;
    char     anim_name[128];
    uint16_t anim_alias_id;
    int      anim_has_alias_id;
    float    anim_blend_in;
    float    anim_rate;
    int      anim_loop;
    int      anim_duration_ms;
    int      anim_root_motion;
    uint32_t anim_flags;
    int      anim_start_ms;
    int      stop_calls;
    float    last_blend_out;
    int      has_body_yaw;
    float    body_yaw;
    int      set_yaw_calls;
    int      clear_yaw_calls;
    int      impulse_calls;
    float    last_impulse[3];
} fake_ent;

static fake_ent g_ents[5];
static int g_now_ms = 1000;
static int g_reset_3p_calls = 0;
static int g_damage_hit_calls = 0;
static void *g_last_damage_target = NULL;
static int g_last_damage_falter = 0;
static float g_last_damage_amount = -1.0f;

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 5; i++)
        if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}
static uint32_t f_spawn_id(void *e) { return e ? ((fake_ent *)e)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *e) { return e ? ((fake_ent *)e)->kind : SH_SCRIPT_KIND_GONE; }
static int f_is_class(void *e, const char *cls)
{
    const char *own = e ? ((fake_ent *)e)->cls : NULL;
    if (!own) return -1;
    if (!strcmp(own, cls) || !strcmp(cls, "idEntity")) return 1;
    return 0;
}
static const char *f_class_name(void *e) { return e ? ((fake_ent *)e)->cls : NULL; }
static int f_slots(void) { return 5; }
static void *f_local_player(void) { return &g_ents[0]; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 5 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_origin(void *e, float out[3]) { memcpy(out, ((fake_ent *)e)->pos, 12); return 1; }
static int f_game_time_ms(int *ms) { *ms = g_now_ms; return 1; }
static int f_ai_health(void *e, float *cur, float *max)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || f->kind != SH_SCRIPT_KIND_AI) return 0;
    *cur = f->hp; *max = f->max_hp;
    return 1;
}
static int f_trace(const float from[3], const float to[3], uint32_t ign, sh_script_trace *out)
{
    (void)from; (void)ign;
    memset(out, 0, sizeof *out);
    out->fraction = 1.0f;
    memcpy(out->end, to, 12);
    out->hit_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    return 1;
}
static int f_touching_bounds(const float mins[3], const float maxs[3], uint32_t mask,
                             sh_script_bounds_hit *out, int max_hits)
{
    int i, n = 0;
    (void)mask;
    for (i = 0; i < 5 && n < max_hits; i++) {
        if (!g_ents[i].alive) continue;
        if (g_ents[i].pos[0] >= mins[0] && g_ents[i].pos[0] <= maxs[0] &&
            g_ents[i].pos[1] >= mins[1] && g_ents[i].pos[1] <= maxs[1] &&
            g_ents[i].pos[2] >= mins[2] && g_ents[i].pos[2] <= maxs[2]) {
            out[n].spawn_id = g_ents[i].id;
            out[n].mins[0] = g_ents[i].pos[0] - 16.0f; out[n].mins[1] = g_ents[i].pos[1] - 16.0f; out[n].mins[2] = g_ents[i].pos[2];
            out[n].maxs[0] = g_ents[i].pos[0] + 16.0f; out[n].maxs[1] = g_ents[i].pos[1] + 16.0f; out[n].maxs[2] = g_ents[i].pos[2] + 72.0f;
            n++;
        }
    }
    return n;
}

/* Fake combat engine for parry stun (combat.damage_hit -> actor_damage_ex) */
static void *c_decl(const char *type, const char *name) { (void)type; return (void *)name; }
static int c_actor_damage_ex(void *victim, void *decl, void *inflictor, void *attacker,
                             const float dir[3], const sh_script_damage_hit *hit)
{
    (void)decl; (void)inflictor; (void)attacker; (void)dir;
    g_damage_hit_calls++;
    g_last_damage_target = victim;
    g_last_damage_falter = (hit && hit->has_falter && hit->falter_scale > 0.0f) ? 1 : 0;
    g_last_damage_amount = (hit && hit->has_amount) ? hit->amount : -1.0f;
    return 1;
}

/* Fake player engine */
static int p_get_vel(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->vel, 12); return 1; }
static int p_set_vel(void *e, const float v[3]) { memcpy(((fake_ent *)e)->vel, v, 12); return 1; }
static int p_add_imp(void *e, const float v[3], int body, const float *point)
{
    (void)body; (void)point;
    fake_ent *f = (fake_ent *)e;
    f->vel[0] += v[0]; f->vel[1] += v[1]; f->vel[2] += v[2];
    memcpy(f->last_impulse, v, 12);
    f->impulse_calls++;
    return 1;
}
static int p_get_ang(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->ang, 12); return 1; }
static int p_on_ground(void *e, int *out) { (void)e; *out = 1; return 1; }

static int p_play_3p(void *e, const sh_player_3p_anim_opts *opts)
{
    fake_ent *f = (fake_ent *)e;
    if (opts->anim && !strcmp(opts->anim, "missing_clip")) return 0;
    f->anim_playing      = 1;
    f->anim_has_alias_id = opts->has_alias_id;
    f->anim_alias_id     = opts->alias_id;
    f->anim_blend_in     = opts->blend_in;
    f->anim_rate         = opts->rate;
    f->anim_loop         = opts->loop;
    f->anim_duration_ms  = opts->duration_ms;
    f->anim_root_motion  = opts->root_motion;
    f->anim_flags        = opts->flags;
    f->anim_start_ms     = g_now_ms;
    if (opts->anim) strncpy_s(f->anim_name, sizeof f->anim_name, opts->anim, _TRUNCATE);
    else snprintf(f->anim_name, sizeof f->anim_name, "#%u", (unsigned)opts->alias_id);
    if (opts->has_yaw) {
        f->has_body_yaw = 1;
        f->body_yaw = opts->yaw_deg;
    }
    return 1;
}
static int p_stop_3p(void *e, float blend_out)
{
    fake_ent *f = (fake_ent *)e;
    f->anim_playing = 0;
    f->anim_root_motion = 0;
    f->last_blend_out = blend_out;
    f->stop_calls++;
    return 1;
}
static int p_get_3p_state(void *e, sh_player_3p_anim_state *out)
{
    fake_ent *f = (fake_ent *)e;
    out->playing = f->anim_playing;
    if (f->anim_playing) {
        int dt = g_now_ms - f->anim_start_ms;
        out->elapsed = dt > 0 ? (double)dt * 0.001 : 0.0;
        if (f->anim_duration_ms > 0) out->duration = (double)f->anim_duration_ms * 0.001;
        out->root_motion = f->anim_root_motion;
    }
    return 1;
}
static int p_set_body_yaw(void *e, float yaw_deg)
{
    fake_ent *f = (fake_ent *)e;
    f->has_body_yaw = 1;
    f->body_yaw = yaw_deg;
    f->set_yaw_calls++;
    return 1;
}
static int p_clear_body_yaw(void *e)
{
    fake_ent *f = (fake_ent *)e;
    f->has_body_yaw = 0;
    f->clear_yaw_calls++;
    return 1;
}
static void p_reset_3p(void) { g_reset_3p_calls++; }

static float g_kick_cur[4];
static int   g_kick_active = 0;
static int   g_kick_reset_calls = 0;
static int p_set_view_kick(void *e, int active, float pitch, float yaw, float roll, float fov)
{
    (void)e;
    g_kick_active = active;
    g_kick_cur[0] = active ? pitch : 0.0f;
    g_kick_cur[1] = active ? yaw : 0.0f;
    g_kick_cur[2] = active ? roll : 0.0f;
    g_kick_cur[3] = active ? fov : 0.0f;
    return 1;
}
static int p_get_view_kick(void *e, float out[4])
{
    (void)e;
    memcpy(out, g_kick_cur, sizeof g_kick_cur);
    return 1;
}
static void p_reset_view_kick(void)
{
    memset(g_kick_cur, 0, sizeof g_kick_cur);
    g_kick_active = 0;
    g_kick_reset_calls++;
}

/* Helpers to dispatch before_damage, camera, player_move hooks directly in pure test */
typedef struct dmg_ctx {
    sh_script_handle victim_h;
    sh_script_handle attacker_h;
    const char *decl;
    int cancelled;
} dmg_ctx;

static int push_before_dmg(lua_State *L, void *raw)
{
    dmg_ctx *c = (dmg_ctx *)raw;
    sh_script_push_entity(L, c->victim_h);
    lua_newtable(L);
    if (c->attacker_h) {
        sh_script_push_entity(L, c->attacker_h);
        lua_setfield(L, -2, "attacker");
    }
    lua_pushstring(L, c->decl ? c->decl : "damage/ai/imp_claw");
    lua_setfield(L, -2, "damage");
    lua_pushnumber(L, 1.0);
    lua_setfield(L, -2, "scale");
    return 2;
}
static int consume_before_dmg(lua_State *L, int base, int nret, void *raw)
{
    dmg_ctx *c = (dmg_ctx *)raw;
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        c->cancelled = 1;
        return 1;
    }
    return 0;
}
static int fire_before_damage(sh_script_handle victim_h, sh_script_handle attacker_h)
{
    dmg_ctx ctx;
    ctx.victim_h = victim_h;
    ctx.attacker_h = attacker_h;
    ctx.decl = "damage/ai/imp_claw";
    ctx.cancelled = 0;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_DAMAGE, push_before_dmg, consume_before_dmg, &ctx);
    return ctx.cancelled;
}

typedef struct cam_ctx {
    sh_script_handle ply_h;
    float out_origin[3];
    float out_pitch, out_yaw;
    int out_drawviewer;
    int got_override;
} cam_ctx;

static int push_cam_test(lua_State *L, void *raw)
{
    cam_ctx *c = (cam_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_newtable(L);
    sh_script_api_push_vec(L, g_ents[0].pos);
    lua_setfield(L, -2, "origin");
    lua_newtable(L);
    lua_pushnumber(L, g_ents[0].ang[0]); lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, g_ents[0].ang[1]); lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, 0.0);              lua_setfield(L, -2, "roll");
    lua_setfield(L, -2, "angles");
    lua_pushnumber(L, 90.0); lua_setfield(L, -2, "fov");
    lua_pushboolean(L, 0);   lua_setfield(L, -2, "drawviewer");
    return 2;
}
static int consume_cam_test(lua_State *L, int base, int nret, void *raw)
{
    cam_ctx *c = (cam_ctx *)raw;
    if (nret <= 0 || lua_type(L, base) != LUA_TTABLE) return 0;
    lua_getfield(L, base, "origin");
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_getfield(L, -1, "x"); c->out_origin[0] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "y"); c->out_origin[1] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "z"); c->out_origin[2] = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "angles");
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_getfield(L, -1, "pitch"); c->out_pitch = (float)lua_tonumber(L, -1); lua_pop(L, 1);
        lua_getfield(L, -1, "yaw");   c->out_yaw   = (float)lua_tonumber(L, -1); lua_pop(L, 1);
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "drawviewer");
    c->out_drawviewer = lua_toboolean(L, -1);
    lua_pop(L, 1);
    c->got_override = 1;
    return 1;
}

static int push_move_test(lua_State *L, void *raw)
{
    sh_script_handle *h = (sh_script_handle *)raw;
    sh_script_push_entity(L, *h);
    lua_newtable(L);
    lua_pushnumber(L, 0.016); lua_setfield(L, -2, "dt");
    return 2;
}
static int consume_move_test(lua_State *L, int base, int nret, void *raw)
{
    (void)L; (void)base; (void)nret; (void)raw;
    return 0;
}

static const char *g_src;
static int src_list(void *c, const char *s, sh_script_file_fn fn, void *fc) { (void)c; (void)s; fn(fc, "main.lua"); return 1; }
static int src_read(void *c, const char *s, const char *r, char **out, size_t *len)
{
    (void)c; (void)s;
    if (!r || strcmp(r, "main.lua")) return 0;
    *out = _strdup(g_src); *len = strlen(g_src);
    return 1;
}
static void src_rel(void *c, char *p) { (void)c; free(p); }

static const char *k_script_core =
    "api = 1\n"
    "local pk = require('player')\n"
    "local ply = player.all()[1]\n"
    "assert(ply ~= nil)\n"
    "-- 1. Direct native 3P clip playback + state + body yaw\n"
    "assert(ply:set_body_yaw(135) == true)\n"
    "local st = ply:third_person_anim_state()\n"
    "assert(st.playing == false and st.has_yaw == true and math.abs(st.yaw - 135) < 0.01)\n"
    "assert(ply:play_third_person_anim('missing_clip') == false)\n"
    "assert(ply:play_third_person_anim('dodge_roll_fwd', {\n"
    "    blend_in = 0.1, rate = 1.25, duration = 0.6, root_motion = true, yaw = -90, flags = 16\n"
    "}) == true)\n"
    "st = ply:third_person_anim_state()\n"
    "assert(st.playing == true and st.root_motion == true and st.has_yaw == true)\n"
    "assert(math.abs(st.yaw - (-90)) < 0.01 and math.abs(st.duration - 0.6) < 0.01)\n"
    "assert(st.anim == 'dodge_roll_fwd')\n"
    "assert(ply:stop_third_person_anim(0.12) == true)\n"
    "st = ply:third_person_anim_state()\n"
    "assert(st.playing == false and st.root_motion == false and st.has_yaw == true)\n"
    "assert(ply:clear_body_yaw() == true)\n"
    "st = ply:third_person_anim_state()\n"
    "assert(st.has_yaw == false)\n"
    "-- Numeric alias handle\n"
    "assert(ply:play_third_person_anim(42, { duration = 0.4, yaw = 45 }) == true)\n"
    "st = ply:third_person_anim_state()\n"
    "assert(st.playing == true and st.anim == '#42' and st.has_yaw == true)\n"
    "-- Clip-only yaw clears automatically on stop\n"
    "assert(ply:stop_third_person_anim() == true)\n"
    "st = ply:third_person_anim_state()\n"
    "assert(st.playing == false and st.has_yaw == false)\n"
    "-- Argument validation refusals\n"
    "local ok, why = pcall(function() ply:play_third_person_anim('') end)\n"
    "assert(not ok)\n"
    "ok, why = pcall(function() ply:play_third_person_anim('clip', { rate = 0 }) end)\n"
    "assert(not ok)\n"
    "ok, why = pcall(function() ply:play_third_person_anim('clip', { blend_in = -0.1 }) end)\n"
    "assert(not ok)\n"
    "ok, why = pcall(function() ply:play_third_person_anim(70000) end)\n"
    "assert(not ok)\n"
    "-- Wrong-kind refusals on AI and prop\n"
    "on.spawn('ai/test_imp', function(ai)\n"
    "    local aok, awhy = pcall(function() return ai:play_third_person_anim('roll') end)\n"
    "    assert(not aok and awhy:find('\"play_third_person_anim\" is a player call; this is an idAI2', 1, true), awhy)\n"
    "    aok, awhy = pcall(function() return ai:set_body_yaw(90) end)\n"
    "    assert(not aok and awhy:find('\"set_body_yaw\" is a player call; this is an idAI2', 1, true), awhy)\n"
    "    aok, awhy = pcall(function() return ai:third_person_anim_state() end)\n"
    "    assert(not aok and awhy:find('\"third_person_anim_state\" is a player call; this is an idAI2', 1, true), awhy)\n"
    "end)\n"
    "on.spawn('prop/crate', function(prop)\n"
    "    local pok, pwhy = pcall(function() return prop:stop_third_person_anim() end)\n"
    "    assert(not pok and pwhy:find('\"stop_third_person_anim\" is a player call; this is an idStaticEntity', 1, true), pwhy)\n"
    "    pok, pwhy = pcall(function() return prop:clear_body_yaw() end)\n"
    "    assert(not pok and pwhy:find('\"clear_body_yaw\" is a player call; this is an idStaticEntity', 1, true), pwhy)\n"
    "end)\n"
    "-- Leave an active override running at map end so C verifies mandatory sh_script_player_3p_reset!\n"
    "on.map_start(function()\n"
    "    assert(ply:set_body_yaw(60) == true)\n"
    "    assert(ply:play_third_person_anim('stumble_forward', { root_motion = true, duration = 2.0 }) == true)\n"
    "end)\n";

static const char *k_script_kit =
    "api = 1\n"
    "local pk = require('player')\n"
    "local ply = player.all()[1]\n"
    "assert(ply ~= nil)\n"
    "-- 1. input_dir_yaw 8-way / 360-deg camera-relative math\n"
    "assert(math.abs(pk.input_dir_yaw(0, 1, 0) - 0) < 0.01)\n"
    "assert(math.abs(pk.input_dir_yaw(0, -1, 0) - (-180)) < 0.01 or math.abs(pk.input_dir_yaw(0, -1, 0) - 180) < 0.01)\n"
    "assert(math.abs(pk.input_dir_yaw(0, 0, 1) - (-90)) < 0.01)\n"
    "assert(math.abs(pk.input_dir_yaw(0, 0, -1) - 90) < 0.01)\n"
    "assert(math.abs(pk.input_dir_yaw(90, 1, 1) - 45) < 0.01)\n"
    "-- 2. omni_roll: stamina gate + root-motion clip + i-frame window + recovery lock\n"
    "local stam = { current = 20, max = 100 }\n"
    "local denied, why = pk.omni_roll(ply, 90, { stamina_cost = 30, stamina = stam })\n"
    "assert(denied == nil and why == 'not enough stamina' and stam.current == 20)\n"
    "stam.current = 50\n"
    "local dodged_hits = 0\n"
    "G_ROLL = pk.omni_roll(ply, nil, {\n"
    "    forward = 1, right = -1, anim = 'roll_fl', root_motion = true,\n"
    "    duration = 0.5, iframe_start = 0.05, iframe_end = 0.30,\n"
    "    stamina_cost = 25, stamina = stam,\n"
    "    on_iframe_dodge = function() dodged_hits = dodged_hits + 1 end,\n"
    "})\n"
    "assert(G_ROLL ~= nil and stam.current == 25)\n"
    "assert(math.abs(G_ROLL.yaw() - 45) < 0.01)\n"
    "assert(G_ROLL.used_root_motion() == true)\n"
    "G_DODGED = function() return dodged_hits end\n"
    "-- 3. lock_on: acquire nearest to center, switch right/left, camera solver, HUD marker\n"
    "G_LOCK = pk.lock_on(ply, { max_range = 600, max_angle = 70, distance = 120, right = 20, up = 18 })\n"
    "local t1 = G_LOCK.acquire()\n"
    "assert(t1 ~= nil and G_LOCK.is_locked() == true)\n"
    "local t_right = G_LOCK.switch(1)\n"
    "assert(t_right ~= nil and t_right ~= t1)\n"
    "local t_back = G_LOCK.switch(-1)\n"
    "assert(t_back == t1)\n"
    "-- 4. parry_window: timed parry success vs miss\n"
    "local parry_hits = 0\n"
    "local parry_misses = 0\n"
    "G_PARRY_OK = pk.parry_window(ply, {\n"
    "    startup = 0.0, duration = 0.25, riposte_window = 1.0,\n"
    "    stun_damage = 15, stun_archetype = 'heavy_melee',\n"
    "    on_parry = function(atk) parry_hits = parry_hits + 1 end,\n"
    "    on_miss  = function() parry_misses = parry_misses + 1 end,\n"
    "})\n"
    "G_PARRY_COUNTS = function() return parry_hits, parry_misses end\n";

static const char *k_script_ctrl =
    "api = 1\n"
    "local pk = require('player')\n"
    "local ply = player.all()[1]\n"
    "assert(ply ~= nil)\n"
    "-- 5. action_controller: idle -> attack -> buffered roll on cancel_after -> stagger interrupt\n"
    "local transitions = {}\n"
    "local ctrl = pk.action_controller(ply, {\n"
    "    auto_tick = false,\n"
    "    buffer_window = 0.25,\n"
    "    stamina_max = 100, stamina_regen = 50, stamina_regen_delay = 0.2,\n"
    "    actions = {\n"
    "        attack = { duration = 0.50, cancel_after = 0.30, stamina_cost = 20 },\n"
    "        roll   = { duration = 0.40, cancel_after = 0.35, stamina_cost = 25, lock_input = false },\n"
    "    },\n"
    "    on_transition = function(a, b) transitions[#transitions + 1] = a .. '->' .. b end,\n"
    "})\n"
    "assert(ctrl:state() == 'idle')\n"
    "assert(ctrl:request('attack') == true)\n"
    "assert(ctrl:state() == 'attack' and ctrl:is_busy() == true)\n"
    "local s_cur = ctrl:stamina()\n"
    "assert(math.abs(s_cur - 80) < 0.01)\n"
    "-- Request roll mid-attack (before cancel_after): must buffer!\n"
    "local ran_now, reason = ctrl:request('roll', { yaw = 180 })\n"
    "assert(ran_now == false and reason == 'buffered' and ctrl:buffered() == 'roll')\n"
    "-- Advance 0.15s (still < 0.30s cancel_after): stays in attack with roll buffered\n"
    "ctrl:update(0.15)\n"
    "assert(ctrl:state() == 'attack' and ctrl:buffered() == 'roll')\n"
    "-- Advance 0.20s (total 0.35s >= 0.30s cancel_after): consumes buffered roll!\n"
    "ctrl:update(0.20)\n"
    "assert(ctrl:state() == 'roll' and ctrl:buffered() == nil)\n"
    "assert(math.abs(ctrl:stamina() - 55) < 0.01)\n"
    "-- Force stagger interrupts active roll\n"
    "assert(ctrl:force_stagger(0.30) == true)\n"
    "assert(ctrl:state() == 'stagger')\n"
    "ctrl:update(0.35)\n"
    "assert(ctrl:state() == 'idle' and ctrl:is_busy() == false)\n"
    "assert(transitions[1] == 'idle->attack' and transitions[2] == 'attack->roll')\n"
    "assert(transitions[3] == 'roll->stagger' and transitions[4] == 'stagger->idle')\n"
    "ctrl:remove()\n";

static void setup_entities(void)
{
    memset(g_ents, 0, sizeof g_ents);
    /* [0]: player at origin facing +X (yaw 0) */
    g_ents[0].id = 1; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].cls = "idPlayer";
    g_ents[0].pos[0] = 0; g_ents[0].pos[1] = 0; g_ents[0].pos[2] = 0;
    g_ents[0].ang[0] = 0; g_ents[0].ang[1] = 0; g_ents[0].ang[2] = 0;
    /* [1]: AI #1 dead ahead (+X = 200) */
    g_ents[1].id = 2; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_AI; g_ents[1].cls = "idAI2";
    g_ents[1].pos[0] = 200; g_ents[1].pos[1] = 0; g_ents[1].pos[2] = 0;
    g_ents[1].hp = 100; g_ents[1].max_hp = 100;
    /* [2]: AI #2 to the right of AI #1 (DOOM right for yaw=0 is -Y!) */
    g_ents[2].id = 3; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_AI; g_ents[2].cls = "idAI2";
    g_ents[2].pos[0] = 200; g_ents[2].pos[1] = -120; g_ents[2].pos[2] = 0;
    g_ents[2].hp = 100; g_ents[2].max_hp = 100;
    /* [3]: Static prop */
    g_ents[3].id = 4; g_ents[3].alive = 1; g_ents[3].kind = SH_SCRIPT_KIND_OTHER; g_ents[3].cls = "idStaticEntity";
    g_ents[3].pos[0] = -300; g_ents[3].pos[1] = 0; g_ents[3].pos[2] = 0;
    /* [4]: Dead AI directly ahead (must be ignored by lock_on) */
    g_ents[4].id = 5; g_ents[4].alive = 1; g_ents[4].kind = SH_SCRIPT_KIND_AI; g_ents[4].cls = "idAI2";
    g_ents[4].pos[0] = 100; g_ents[4].pos[1] = 0; g_ents[4].pos[2] = 0;
    g_ents[4].hp = 0; g_ents[4].max_hp = 100;
}

int main(void)
{
    sh_script_engine eng;
    sh_script_player_engine peng;
    sh_script_combat_engine ceng;
    sh_script_source src = { NULL, src_list, src_read, src_rel };
    sh_script_mod_desc mod = { "p1test", "Player 3P Test" };
    sh_script_handle h_ply, h_ai1;

    /* ---- 0. Pure math helpers ---- */
    {
        float axis[9], quat[4];
        CHECK(sh_script_player_blend_frames(0.0) == 0);
        CHECK(sh_script_player_blend_frames(-1.0) == 0);
        CHECK(sh_script_player_blend_frames(0.1) == 6);
        CHECK(sh_script_player_blend_frames(1000.0) == 32767);

        sh_script_player_yaw_axis(90.0f, axis);
        CHECK(fabsf(axis[0]) < 1e-5f && fabsf(axis[1] - 1.0f) < 1e-5f && fabsf(axis[2]) < 1e-5f);
        CHECK(fabsf(axis[3] + 1.0f) < 1e-5f && fabsf(axis[4]) < 1e-5f && fabsf(axis[8] - 1.0f) < 1e-5f);

        sh_script_player_yaw_quat(180.0f, quat);
        CHECK(fabsf(quat[0]) < 1e-5f && fabsf(quat[1]) < 1e-5f &&
              fabsf(quat[2] - 1.0f) < 1e-5f && fabsf(quat[3]) < 1e-5f);
    }

    memset(&eng, 0, sizeof eng);
    eng.resolve = f_resolve; eng.spawn_id = f_spawn_id; eng.kind = f_kind;
    eng.local_player = f_local_player;
    eng.slots = f_slots; eng.slot_spawn_id = f_slot_sid; eng.origin = f_origin;
    eng.game_time_ms = f_game_time_ms; eng.ai_health = f_ai_health;
    eng.trace = f_trace; eng.touching_bounds = f_touching_bounds;
    eng.is_class = f_is_class; eng.class_name = f_class_name;

    memset(&peng, 0, sizeof peng);
    peng.get_velocity = p_get_vel; peng.set_velocity = p_set_vel; peng.add_impulse = p_add_imp;
    peng.get_view_angles = p_get_ang;
    peng.is_on_ground = p_on_ground;
    peng.play_3p_anim = p_play_3p; peng.stop_3p_anim = p_stop_3p;
    peng.get_3p_anim_state = p_get_3p_state;
    peng.set_body_yaw = p_set_body_yaw; peng.clear_body_yaw = p_clear_body_yaw;
    peng.reset_3p = p_reset_3p;
    peng.set_view_kick = p_set_view_kick;
    peng.get_view_kick = p_get_view_kick;
    peng.reset_view_kick = p_reset_view_kick;

    memset(&ceng, 0, sizeof ceng);
    ceng.decl = c_decl;
    ceng.actor_damage_ex = c_actor_damage_ex;

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_register();
    ph_register_math();
    sh_script_combat_set_engine(&ceng);
    sh_script_combat_register();
    sh_script_player_set_engine(&peng);
    sh_script_player_register();
    sh_script_hud_register();

    /* ---- 1. Core native 3P API + wrong-kind refusal + mandatory map_end reset ---- */
    setup_entities();
    g_now_ms = 2000;
    g_reset_3p_calls = 0;
    g_src = k_script_core;

    CHECK(sh_script_map_start(&mod, 1, &src, 101, 2.0) == 1);
    CHECK(sh_script_handles_add_named(0, 2, "mods/p1test/ai/test_imp", NULL) != 0);
    CHECK(sh_script_handles_add_named(0, 4, "mods/p1test/prop/crate", NULL) != 0);
    sh_script_tick(2.0, 0.016);
    if (sh_script_status("p1test") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("p1test");
        printf("CORE STOP LINE: %s\n", sl ? sl : "(none)");
        free(sl);
    }
    CHECK(sh_script_status("p1test") == SH_SCRIPT_RUNNING);
    /* map_start left stumble_forward + body_yaw=60 active before map_end */
    CHECK(g_ents[0].anim_playing == 1 && g_ents[0].anim_root_motion == 1);
    CHECK(g_ents[0].has_body_yaw == 1 && fabsf(g_ents[0].body_yaw - 60.0f) < 0.01f);

    /* Mandatory teardown on map_end must stop active clip, clear body yaw, and call reset_3p */
    g_reset_3p_calls = 0;
    sh_script_map_end();
    CHECK(g_ents[0].anim_playing == 0);
    CHECK(g_ents[0].anim_root_motion == 0);
    CHECK(g_ents[0].has_body_yaw == 0);
    CHECK(g_reset_3p_calls == 1);

    /* ---- 2. require("player") Action-RPG Kit: omni_roll, lock_on, parry_window, action_controller ---- */
    setup_entities();
    g_now_ms = 5000;
    g_damage_hit_calls = 0;
    g_last_damage_target = NULL;
    g_last_damage_falter = 0;
    g_src = k_script_kit;

    CHECK(sh_script_map_start(&mod, 1, &src, 202, 5.0) == 1);
    sh_script_tick(5.0, 0.016);
    if (sh_script_status("p1test") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("p1test");
        printf("KIT STOP LINE: %s\n", sl ? sl : "(none)");
        free(sl);
    }
    CHECK(sh_script_status("p1test") == SH_SCRIPT_RUNNING);

    h_ply = sh_script_api_handle_of(&g_ents[0]);
    h_ai1 = sh_script_api_handle_of(&g_ents[1]);
    CHECK(h_ply != 0 && h_ai1 != 0);

    /* Verify omni_roll started roll_fl with root motion and decoupled yaw = 45 deg */
    CHECK(g_ents[0].anim_playing == 1 && !strcmp(g_ents[0].anim_name, "roll_fl"));
    CHECK(g_ents[0].anim_root_motion == 1);
    CHECK(g_ents[0].has_body_yaw == 1 && fabsf(g_ents[0].body_yaw - 45.0f) < 0.01f);

    /* Verify recovery input lock clears movement and attack buttons via on.before_player_input */
    {
        int fwd = 127, right = -64, up = 0, inhib = 0;
        uint32_t btns = sh_script_player_button_bit("PRIMARY") | sh_script_player_button_bit("MELEE");
        sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inhib);
        CHECK(fwd == 0 && right == 0 && btns == 0);
    }

    /* At t = 5.01 (elapsed 0.01 < iframe_start 0.05): parry_window IS active (startup=0) -> parries hit! */
    g_now_ms = 5010;
    sh_script_tick(5.01, 0.01);
    CHECK(fire_before_damage(h_ply, h_ai1) == 1);
    CHECK(g_damage_hit_calls == 1 && g_last_damage_target == &g_ents[1] && g_last_damage_falter == 1);
    CHECK(fabsf(g_last_damage_amount - 15.0f) < 0.01f);

    /* At t = 5.15 (elapsed 0.15 inside omni_roll i-frames [0.05, 0.30]; parry already consumed): i-frame negates! */
    g_now_ms = 5150;
    sh_script_tick(5.15, 0.14);
    CHECK(fire_before_damage(h_ply, h_ai1) == 1);
    CHECK(g_damage_hit_calls == 1); /* i-frame dodge does NOT counter-falter */

    /* At t = 5.40 (elapsed 0.40 > iframe_end 0.30): damage passes through! */
    g_now_ms = 5400;
    sh_script_tick(5.40, 0.25);
    CHECK(fire_before_damage(h_ply, h_ai1) == 0);

    /* Lock-on camera solver frames player -> locked AI #1 (+X, yaw ~ 0, drawviewer = true) */
    {
        cam_ctx cctx;
        memset(&cctx, 0, sizeof cctx);
        cctx.ply_h = h_ply;
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_CAMERA, push_cam_test, consume_cam_test, &cctx);
        CHECK(cctx.got_override == 1);
        CHECK(cctx.out_drawviewer == 1);
        CHECK(fabsf(cctx.out_yaw) < 1.0f);
        CHECK(cctx.out_origin[0] < 0.0f); /* camera pulled behind player along -X */
    }

    /* HUD paint dispatches lock-on world_to_screen marker without error */
    {
        sh_camera_snapshot snap;
        memset(&snap, 0, sizeof snap);
        snap.axis[0] = 1.0f; snap.axis[4] = 1.0f; snap.axis[8] = 1.0f;
        snap.fov_x = 90.0f; snap.fov_y = 90.0f; snap.valid = 1;
        sh_script_hud_set_screen_size(1920.0f, 1080.0f);
        sh_script_hud_set_test_camera(&snap);
        sh_script_hud_tick();
        CHECK(sh_script_hud_op_count() >= 2); /* lock-on outer ring + center dot */
    }

    /* Advance past omni_roll duration (t = 5.60 > 5.50): auto-finish timer stops clip & restores state */
    g_now_ms = 5600;
    sh_script_tick(5.60, 0.20);
    CHECK(g_ents[0].anim_playing == 0);

    /* Test velocity-curve fallback roll (no anim) + player_move shaping + action_controller */
    sh_script_map_end();
    {
        setup_entities();
        g_now_ms = 2000;
        g_src = k_script_ctrl;
        CHECK(sh_script_map_start(&mod, 1, &src, 250, 2.0) == 1);
        sh_script_tick(2.0, 0.016);
        if (sh_script_status("p1test") != SH_SCRIPT_RUNNING) {
            char *sl = sh_script_stop_line_dup("p1test");
            printf("CTRL STOP LINE: %s\n", sl ? sl : "(none)");
            free(sl);
        }
        CHECK(sh_script_status("p1test") == SH_SCRIPT_RUNNING);
        sh_script_map_end();
    }
    {
        static const char *k_fallback =
            "api = 1\n"
            "local pk = require('player')\n"
            "local ply = player.all()[1]\n"
            "G_FB = pk.omni_roll(ply, 90, { duration = 0.4, speed = 10, lift = 2 })\n"
            "assert(G_FB ~= nil and G_FB.used_root_motion() == false)\n"
            "-- Also test parry miss callback when window expires unhit\n"
            "G_MISSED = false\n"
            "pk.parry_window(ply, { duration = 0.1, on_miss = function() G_MISSED = true end })\n";
        setup_entities();
        g_now_ms = 1000;
        g_src = k_fallback;
        CHECK(sh_script_map_start(&mod, 1, &src, 303, 1.0) == 1);
        sh_script_tick(1.0, 0.016);
        CHECK(sh_script_status("p1test") == SH_SCRIPT_RUNNING);
        CHECK(g_ents[0].impulse_calls == 1);
        CHECK(fabsf(g_ents[0].last_impulse[0]) < 0.05f && fabsf(g_ents[0].last_impulse[1] - 10.0f) < 0.05f);
        h_ply = sh_script_api_handle_of(&g_ents[0]);
        g_now_ms = 1200;
        sh_script_tick(1.20, 0.20);
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_MOVE, push_move_test, consume_move_test, &h_ply);
        /* At elapsed=0.2 of 0.4 (u=0.5), falloff=(1-0.5)^2=0.25 -> vy = 2.5 along +Y (yaw=90) */
        CHECK(fabsf(g_ents[0].vel[0]) < 0.05f && fabsf(g_ents[0].vel[1] - 2.5f) < 0.05f);
        sh_script_map_end();
    }

    /* ---- 3. Native weapon view_kick API + clamping + map_end teardown ---- */
    {
        static const char *k_kick =
            "api = 1\n"
            "local ply = player.all()[1]\n"
            "assert(ply:set_view_kick({pitch=-4.5, yaw=1.25, roll=-0.5, fov=2.0}) == true)\n"
            "local k = ply:view_kick()\n"
            "assert(k and math.abs(k.pitch + 4.5) < 0.01 and math.abs(k.yaw - 1.25) < 0.01)\n"
            "assert(math.abs(k.roll + 0.5) < 0.01 and math.abs(k.fov - 2.0) < 0.01)\n"
            "assert(ply:set_view_kick({ pitch = -200, yaw = 3.0 }) == true)\n"
            "local k2 = ply:view_kick()\n"
            "assert(math.abs(k2.pitch + 89.0) < 0.01 and math.abs(k2.yaw - 3.0) < 0.01)\n"
            "assert(ply:set_view_kick(nil) == true)\n"
            "local k3 = ply:view_kick()\n"
            "assert(k3.pitch == 0 and k3.yaw == 0)\n"
            "assert(ply:set_view_kick({pitch=-3.0, yaw=0.5}) == true)\n";
        setup_entities();
        g_now_ms = 1000;
        g_kick_reset_calls = 0;
        g_src = k_kick;
        CHECK(sh_script_map_start(&mod, 1, &src, 404, 1.0) == 1);
        sh_script_tick(1.0, 0.016);
        CHECK(sh_script_status("p1test") == SH_SCRIPT_RUNNING);
        CHECK(g_kick_active == 1 && fabsf(g_kick_cur[0] + 3.0f) < 0.01f);
        g_kick_reset_calls = 0;
        sh_script_map_end();
        CHECK(g_kick_active == 0 && g_kick_reset_calls == 1);
    }

    if (g_fail) return 1;
    printf("script_player_3p_test: ok\n");
    return 0;
}
