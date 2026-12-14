/* script_platform_api_test.c -- offline pure-C unit tests for Phases 3-5
 * of the DOOM 2016 Engine API and Lua Domain Kits:
 *   - Pillar 3: Player physics, water swimming, impulses, gravity, move_type, view_angles
 *   - Pillar 4: Camera overrides, third_person_body, set_fp_hands, set_camera, fade_screen
 *   - Pillar 5: Scripted weapons (SWEP), weapon.lua kit, active/give/select_weapon
 *   - Pillar 6: Renderer-agnostic 2D HUD (on.hud_paint) + 3D Play draw3d.*
 *   - Pillar 9: Wwise audio (post_event/stop_playing/rtpc/state/switch/register_obj)
 *               + automatic map-end teardown of tracked playing IDs & game objects
 *   - Pillar 10: on.before_snapmap_action cancel, timeline play/pause/resume/seek/elapsed,
 *               link_encounter
 *   - Typed handles: a method lives on its handle kind (player and projectile gravity side by side), a call
 *               on another kind raises one sentence, and a handle's kind is read once
 *   - Domain Kits: require("weapon"), require("player"), require("enemy")
 *   - Strict Map Isolation: zero bleed after sh_script_map_end(). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/physics/physics.h"
#include "script/api/net/script_api_net.h"
#include "script/api/player/script_api_player.h"
#include "script/api/player/script_api_camera.h"
#include "script/api/weapon/script_api_weapon.h"
#include "script/api/ui/script_api_hud.h"
#include "script/api/audio/script_api_audio.h"
#include "script/api/snapmap/script_api_snapmap.h"
#include "script/api/render/script_api_combat.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

typedef struct fake_ent {
    uint32_t id;
    int alive, kind;
    float pos[3], vel[3], ang[3], grav[3], water;
    int move_type, on_ground, fp_hands, tl_elapsed, tl_paused, tl_playing;
    char weapon[64], given[64];
    void *linked_enc;
    void *cam_ent;
    float fade_rgba[4], fade_dur;
    const char *cls;            /* its engine class, which decides its handle's kind */
} fake_ent;

static fake_ent g_ents[6];
static int g_audio_stopped_ids[16], g_naudio_stopped;
static uint64_t g_audio_reg_objs[16]; static int g_naudio_reg;
static uint64_t g_audio_unreg_objs[16]; static int g_naudio_unreg;
static uint64_t g_last_audio_obj;
static char g_last_rtpc[32]; static float g_last_rtpc_val;
static uint32_t g_last_state_g, g_last_state_s;
static char g_last_sw_g[32], g_last_sw_s[32];
static uint32_t g_next_pid = 100;
static float g_proj_grav_z;
static int g_ai_vel_event_called;

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 6; i++) if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}
static uint32_t f_spawn_id(void *e) { return e ? ((fake_ent *)e)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *e) { return e ? ((fake_ent *)e)->kind : SH_SCRIPT_KIND_GONE; }
/* Typed handles: the fake's class, with idProjectile_Rocket descending from idProjectile and all from idEntity. */
static int g_class_reads;
static int f_is_class(void *e, const char *cls)
{
    const char *own = ((fake_ent *)e)->cls;
    g_class_reads++;
    if (!own) return -1;
    if (!strcmp(own, cls) || !strcmp(cls, "idEntity")) return 1;
    return !strcmp(own, "idProjectile_Rocket") && !strcmp(cls, "idProjectile");
}
static const char *f_class_name(void *e) { return ((fake_ent *)e)->cls; }
static int f_slots(void) { return 6; }
static void *f_local_player(void) { return &g_ents[0]; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 6 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_origin(void *e, float out[3]) { memcpy(out, ((fake_ent *)e)->pos, 12); return 1; }
static int f_game_time_ms(int *ms) { *ms = 5000; return 1; }
static int f_event(void *e, const char *name, const sh_script_earg *args, int n, sh_script_earg *ret, int post)
{
    fake_ent *f = (fake_ent *)e;
    (void)post;
    if (!f || !name) return 0;
    if (!strcmp(name, "setGravity") && n == 1 && args[0].type == 'v') {
        g_proj_grav_z = args[0].v[2];
        return 1;
    }
    if (!strcmp(name, "getLinearVelocity") && ret) {
        g_ai_vel_event_called++;
        ret->type = 'v';
        memcpy(ret->v, f->vel, 12);
        return 1;
    }
    if (!strcmp(name, "setLinearVelocity") && n == 1 && args[0].type == 'v') {
        g_ai_vel_event_called++;
        memcpy(f->vel, args[0].v, 12);
        return 1;
    }
    if (!strcmp(name, "setViewAngles") && n == 1 && args[0].type == 'a') {
        memcpy(f->ang, args[0].v, 12);
        return 1;
    }
    return 0;
}

/* Player fake ops */
static int p_get_vel(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->vel, 12); return 1; }
static int p_set_vel(void *e, const float v[3]) { memcpy(((fake_ent *)e)->vel, v, 12); return 1; }
static int p_add_imp(void *e, const float v[3], int body, const float *point) {
    (void)body; (void)point;
    fake_ent *f = (fake_ent *)e;
    f->vel[0] += v[0]; f->vel[1] += v[1]; f->vel[2] += v[2];
    return 1;
}
static int p_get_ang(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->ang, 12); return 1; }
static int p_get_water(void *e, float *w) { *w = ((fake_ent *)e)->water; return 1; }
static int p_set_water(void *e, float w) { ((fake_ent *)e)->water = w; return 1; }
static int p_set_grav_vec(void *e, const float g[3]) { memcpy(((fake_ent *)e)->grav, g, 12); return 1; }
static int p_set_grav_scale(void *e, float s) { (void)e; (void)s; return 1; }
static int p_get_grav(void *e, float g[3], float *s) { memcpy(g, ((fake_ent *)e)->grav, 12); if (s) *s = 1.0f; return 1; }
static int p_get_mt(void *e, int *mt) { *mt = ((fake_ent *)e)->move_type; return 1; }
static int p_set_noclip(void *e, int on) { ((fake_ent *)e)->move_type = on ? SH_MOVE_TYPE_NOCLIP : SH_MOVE_TYPE_NORMAL; return 1; }
static int p_crouch(void *e, int *out) { (void)e; *out = 0; return 1; }
static int p_on_ground(void *e, int *out) { *out = ((fake_ent *)e)->on_ground; return 1; }

/* Camera fake ops */
static void *c_3p_body(void *e) { (void)e; return &g_ents[2]; }
static int c_fp_reasons(void *e, uint32_t *mask) { *mask = ((fake_ent *)e)->fp_hands ? 0 : 4; return 1; }
static int c_set_fp(void *e, int on, int transition, uint32_t reason) { (void)transition; (void)reason; ((fake_ent *)e)->fp_hands = on; return 1; }
static int c_set_cam(void *e, void *cam) { ((fake_ent *)e)->cam_ent = cam; return 1; }
static int c_rel_cam(void *e, void *cam) { if (((fake_ent *)e)->cam_ent == cam) ((fake_ent *)e)->cam_ent = NULL; return 1; }
static int c_rst_cam(void *e) { ((fake_ent *)e)->cam_ent = NULL; return 1; }
static int c_fade(void *e, float dur, const float from_rgba[4], const float to_rgba[4], float hold, int priority) {
    (void)priority;
    (void)from_rgba; (void)hold;
    memcpy(((fake_ent *)e)->fade_rgba, to_rgba, 16);
    ((fake_ent *)e)->fade_dur = dur;
    return 1;
}
static int c_letterbox(void *e, float dur, float f, float t) { (void)e; (void)dur; (void)f; (void)t; return 1; }

/* Weapon fake ops */
static int w_active(void *e, char *out, size_t cap) { strncpy_s(out, cap, ((fake_ent *)e)->weapon, _TRUNCATE); return 1; }
static int w_give(void *e, const char *d) { strncpy_s(((fake_ent *)e)->given, 64, d, _TRUNCATE); return 1; }
static int w_select(void *e, const char *d) { strncpy_s(((fake_ent *)e)->weapon, 64, d, _TRUNCATE); return 1; }

/* Audio fake ops */
static uint32_t a_id(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static uint32_t a_post(uint32_t ev, uint64_t obj) { (void)ev; g_last_audio_obj = obj; return ++g_next_pid; }
static int a_stop_pid(uint32_t pid, int fade) { (void)fade; if (g_naudio_stopped < 16) g_audio_stopped_ids[g_naudio_stopped++] = (int)pid; return 1; }
static int a_stop_all(uint64_t obj) { g_last_audio_obj = obj; return 1; }
static int a_rtpc(const char *n, float v, uint64_t o, int f) { (void)f; g_last_audio_obj = o; strncpy_s(g_last_rtpc, 32, n, _TRUNCATE); g_last_rtpc_val = v; return 1; }
static int a_get_state(const char *name, uint32_t *out) { (void)name; *out = 19; return 1; }
static int a_get_rtpc(const char *name, uint64_t obj, float *out) { (void)name; (void)obj; *out = 2; return 1; }
static int a_state(uint32_t g, uint32_t s) { g_last_state_g = g; g_last_state_s = s; return 1; }
static int a_switch(const char *g, const char *s, uint64_t o) { g_last_audio_obj = o; strncpy_s(g_last_sw_g, 32, g, _TRUNCATE); strncpy_s(g_last_sw_s, 32, s, _TRUNCATE); return 1; }
static int a_reg(uint64_t o, uint32_t fl) { (void)fl; if (g_naudio_reg < 16) g_audio_reg_objs[g_naudio_reg++] = o; return 1; }
static int a_unreg(uint64_t o) { if (g_naudio_unreg < 16) g_audio_unreg_objs[g_naudio_unreg++] = o; return 1; }
static int a_pos(uint64_t o, const float p[3], const float f[3], const float u[3]) { g_last_audio_obj = o; (void)p; (void)f; (void)u; return 1; }
/* Simulate entity 0 (player1) returning 0 from entity_game_obj; opt_game_obj must remap to SH_AUDIO_GAMEOBJ_ENT0 */
static uint64_t a_ent_obj(void *e) { fake_ent *f = (fake_ent *)e; return f == &g_ents[0] ? 0 : f->id; }
static int a_pcm(void) { return 1; }

/* SnapMap fake ops */
static int sm_link(void *ai, void *enc) { ((fake_ent *)ai)->linked_enc = enc; return 1; }
static int sm_play(void *tl, void *act) { (void)act; ((fake_ent *)tl)->tl_playing = 1; ((fake_ent *)tl)->tl_elapsed = 0; return 1; }
static int sm_stop(void *tl) { ((fake_ent *)tl)->tl_playing = 0; ((fake_ent *)tl)->tl_elapsed = -1; return 1; }
static int sm_pause(void *tl) { ((fake_ent *)tl)->tl_paused = 1; return 1; }
static int sm_resume(void *tl) { ((fake_ent *)tl)->tl_paused = 0; return 1; }
static int sm_seek(void *tl, int ms) { ((fake_ent *)tl)->tl_elapsed = ms; return 1; }
static int sm_elapsed(void *tl) { return ((fake_ent *)tl)->tl_elapsed; }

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

static float fake_glyph_adv(uint32_t ch)
{
    if (ch == 'I' || ch == 'i' || ch == ' ') return 4.0f;
    if (ch == 'W' || ch == 'M') return 14.0f;
    return 9.0f;
}

static const char *k_script =
    "api = 1\n"
    "local weapon = require('weapon')\n"
    "local kit = require('player')\n"
    "local enemy = require('enemy')\n"
    "local hud_kit = require('hud')\n"
    "assert(type(weapon.register) == 'function')\n"
    "assert(type(kit.third_person_camera) == 'function')\n"
    "assert(type(kit.water_volume) == 'function')\n"
    "assert(type(enemy.bind) == 'function')\n"
    "assert(type(hud_kit.panel) == 'function' and type(hud_kit.bar) == 'function')\n"
    "assert(type(hud_kit.reticle) == 'function' and hud_kit.crosshair == hud_kit.reticle)\n"
    "assert(type(hud_kit.world_marker) == 'function' and type(hud_kit.cursor_hit_test) == 'function')\n"
    "assert(hud_kit.WIDGETS.RETICLE == 8 and hud_kit.WIDGETS.HEALTH == 1)\n"
    "assert(not pcall(function() return on.weapon_attack end))\n"
    "local ran = false\n"
    "local alt_fired = 0\n"
    "local stock_events = {}\n"
    "local fake_ply = { hud_element = function(self, name)\n"
    "    stock_events[1] = name\n"
    "    local elem = {}\n"
    "    for _, k in ipairs({'set_rect','set_color','set_text','set_text_scale','hide','remove'}) do\n"
    "        elem[k] = function(_, v) stock_events[#stock_events+1] = { k, v }; return true end\n"
    "    end\n"
    "    return elem\n"
    "end }\n"
    "local se = hud_kit.stock_element(fake_ply, 'bench_e_tag', {\n"
    "    x = 100, y = 200, w = 128, h = 32, color = {1, 0.5, 0, 1}, text = 'READY', text_scale = 1.25\n"
    "})\n"
    "se:show(false)\n"
    "se:destroy()\n"
    "assert(#stock_events == 7)\n"
    "assert(stock_events[1] == 'bench_e_tag')\n"
    "assert(stock_events[2][1] == 'set_rect' and stock_events[2][2] == 100)\n"
    "assert(stock_events[3][1] == 'set_color' and stock_events[3][2][2] == 0.5)\n"
    "assert(stock_events[4][1] == 'set_text' and stock_events[4][2] == 'READY')\n"
    "assert(stock_events[5][1] == 'set_text_scale' and stock_events[5][2] == 1.25)\n"
    "assert(stock_events[6][1] == 'hide' and stock_events[7][1] == 'remove')\n"
    "weapon.register('weapon/player/test_blade', {\n"
    "    primary_fire = function(ply, name, info)\n"
    "        assert(type(info) == 'table' and info.weapon == name)\n"
    "        return false\n"
    "    end,\n"
    "    secondary_fire = function(ply, name)\n"
    "        alt_fired = alt_fired + 1\n"
    "        audio.set_rtpc('alt_fired', alt_fired)\n"
    "    end,\n"
    "})\n"
    "on.before_player_input('test_cmd_aliases', function(ply, cmd)\n"
    "    if cmd:held('PRIMARY') then\n"
    "        cmd:clear_button('PRIMARY')\n"
    "        cmd:set_button('ZOOM')\n"
    "    end\n"
    "end)\n"
    "local kit_panel = hud_kit.panel({\n"
    "    key = 'k2_panel', x = 50, y = 40, w = 220, h = 90, title = 'PANEL',\n"
    "    border = {1, 1, 1, 1}\n"
    "})\n"
    "local kit_bar = hud_kit.bar({\n"
    "    key = 'k2_bar', x = 50, y = 140, w = 180, h = 16, fraction = 0.75, label = '75%'\n"
    "})\n"
    "local kit_ret = hud_kit.reticle({\n"
    "    key = 'k2_ret', gap = 6, length = 10, dot_radius = 2, ring_radius = 20,\n"
    "    arc_radius = 24, arc_fraction = 0.5, material = 'hud/reticle', size = 32, angle_deg = 45,\n"
    "    hide_stock = true\n"
    "})\n"
    "local kit_mark = hud_kit.world_marker({\n"
    "    key = 'k2_mark', target = { x = 100, y = 0, z = 0 }, label = 'TARGET', bar_fraction = 0.6\n"
    "})\n"
    "assert(kit_panel:contains(100, 80) == true and kit_panel:contains(10, 10) == false)\n"
    "on.hud_paint('test_hud', function(hud)\n"
    "    assert(hud.width == 2560 and hud.height == 1440)\n"
    "    hud.rect(10, 20, 100, 30, {1, 0, 0, 0.8})\n"
    "    hud.bar(10, 60, 200, 14, 0.5, {0, 1, 0, 1})\n"
    "    hud.text(10, 90, 'SOULS HUD', { color = {1, 1, 1, 1}, scale = 1.5 })\n"
    "    hud.image_rot(100, 100, 64, 64, 90, 'hud/icon', {1, 1, 1, 1})\n"
    "    hud.image(10, 130, 32, 32, native('textures/guis/stock_icon'))\n"
    "    hud.image(10, 170, 32, 32, '')\n"
    "    hud.line(10, 10, 200, 100, 3, {1, 0.5, 0, 1})\n"
    "    hud.circle(400, 300, 40, { color = {0, 1, 1, 1}, filled = false, thickness = 2, segments = 24 })\n"
    "    hud.arc(400, 300, 50, -90, 90, { thickness = 4, color = {1, 1, 0, 1}, segments = 16 })\n"
    "    local mw, mh = ui.measure_text('^1AB\\nCD', { scale = 2.0, proportional = false })\n"
    "    assert(math.abs(mw - 32) < 0.01 and math.abs(mh - 64) < 0.01)\n"
    "    local pw, ph = ui.measure_text('IW', { scale = 1.0, proportional = true })\n"
    "    assert(math.abs(pw - 18) < 0.01 and math.abs(ph - 16) < 0.01)\n"
    "    local sx, sy, vis = ui.world_to_screen({ x = 100, y = 0, z = 0 })\n"
    "    assert(vis == true and math.abs(sx - 1280) < 0.5 and math.abs(sy - 720) < 0.5)\n"
    "    local sx2, sy2, vis2 = ui.world_to_screen(100, -100, 0)\n"
    "    assert(vis2 == true and math.abs(sx2 - 2560) < 0.5 and math.abs(sy2 - 720) < 0.5)\n"
    "    local bx = ui.world_to_screen({ x = -50, y = 0, z = 0 })\n"
    "    assert(bx == nil)\n"
    "    local cx, cy, cact = ui.cursor()\n"
    "    assert(math.abs(cx - 120) < 0.01 and math.abs(cy - 85) < 0.01 and cact == true)\n"
    "    local hit = hud_kit.cursor_hit_test(50, 40, 220, 90)\n"
    "    assert(hit == true and kit_panel:hovered() == true)\n"
    "    local hit_out = hud_kit.cursor_hit_test(500, 500, 20, 20)\n"
    "    draw3d.line({0,0,0}, {1,2,3}, {1,0,0,1}, true)\n"
    "    draw3d.line({0,0,0}, {1,2,3}, {0,0,1,1}, false)\n"
    "    draw3d.box({0,0,0}, {1,1,1}, {0,1,0,1})\n"
    "    assert(hit_out == false)\n"
    "end)\n"
    "on.before_snapmap_action('gate_voice', function(act, inv, info)\n"
    "    if info.class == 'idSnapMapAction_Voice' then return false end\n"
    "end)\n"
    "on.spawn('proj/test_rocket', function(p)\n"
    "    assert(p:set_gravity(800) == true)\n"
    "    assert(p:gravity() == 800)\n"
    "    for i = 1, 50 do assert(p:gravity() == 800) end\n"
    "    local ok, why = pcall(function() return p:set_water_level(1) end)\n"
    "    assert(not ok and why:find('\"set_water_level\" is a player call; this is an idProjectile_Rocket', 1, true), why)\n"
    "end)\n"
    "on.spawn('ai/test_imp', function(ai)\n"
    "    assert(ai:position() ~= nil)\n"
    "    local ok, why = pcall(function() return ai:gravity() end)\n"
    "    assert(not ok and why:find('\"gravity\" is a player and projectile call; this is an idAI2', 1, true), why)\n"
    "    ok, why = pcall(function() return ai:timeline_play() end)\n"
    "    assert(not ok and why:find('\"timeline_play\" is a Timeline call; this is an idAI2', 1, true), why)\n"
    "    assert(type(ai.gravity(player.all()[1])) == 'table')\n"     /* read from a demon, called on a player: the player's runs */
    "    ok, why = pcall(ai.gravity, 5)\n"
    "    assert(not ok and why:find('\"gravity\" needs an entity here, got number', 1, true), why)\n"
    "end)\n"
    "on.spawn('logic/test_timeline', function(tl)\n"
    "    assert(tl:timeline_play() == true)\n"
    "    assert(tl:timeline_elapsed() == 0)\n"
    "    local ok, why = pcall(function() return tl:fire('proj/test_rocket', 'muzzle', tl) end)\n"
    "    assert(not ok and why:find('\"fire\" is a demon call; this is an idTarget_Timeline', 1, true), why)\n"
    "end)\n"
    "on.map_start(function()\n"
    "    local ply = player.all()[1]\n"
    "    assert(ply ~= nil)\n"
    "    assert(ply:is_on_ground() == true)\n"
    "    local ok, why = pcall(function() return ply:timeline_play() end)\n"
    "    assert(not ok and why:find('\"timeline_play\" is a Timeline call; this is an idPlayer', 1, true), why)\n"
    "    ply:set_velocity({10, 20, 30})\n"
    "    local v = ply:velocity()\n"
    "    assert(v.x == 10 and v.y == 20 and v.z == 30)\n"
    "    ply:add_impulse({5, 0, 2})\n"
    "    ply:set_water_level(0.85)\n"
    "    ply:set_gravity({0, 0, -400})\n"
    "    local gv, gs = ply:gravity()\n"
    "    assert(gv.z == -400 and gs == 1)\n"
    "    assert(ply:set_gravity({0, 0, -600}) == true)\n"
    "    local gv2 = ply:gravity()\n"
    "    assert(gv2.z == -600)\n"
    "    ply:set_gravity({0, 0, -400})\n"
    "    assert(ply:set_move_type('noclip') == true and ply:move_type() == 'noclip')\n"
    "    assert(ply:set_move_type('PM_NORMAL') == true and ply:move_type() == 'normal')\n"
    "    assert(ply:set_move_type('dead') == false and ply:move_type() == 'normal')\n"     /* the game's own choice */
    "    assert(not pcall(function() return ply:set_move_type('flying') end))\n"
    "    assert(ply:set_move_type('noclip') == true)\n"
    "    assert(ply:set_view_angles(15, 90, 0) == true)\n"
    "    ply:set_fp_hands(false)\n"
    "    ply:fade_screen(0.5, {from={0, 0, 0, 0}, to={0, 0, 0, 1}, hold=0})\n"
    "    ply:give_weapon(native('weapon/player/test_blade'))\n"
    "    ply:select_weapon(native('weapon/player/test_blade'))\n"
    "    assert(ply:active_weapon() == 'weapon/player/test_blade')\n"
    "    assert(ply:third_person_body() ~= nil)\n"
    "    local ok, pid = audio.post_event('play_test_sfx', ply)\n"
    "    assert(ok)\n"
    "    assert(pid > 100)\n"
    "    assert(audio.register_obj(50001))\n"
    "    audio.set_position(50001, {1, 2, 3})\n"
    "    audio.set_rtpc('combat_intensity', 75.0)\n"
    "    audio.set_state('music_state', 'combat_heavy')\n"
    "    audio.set_switch('footstep', 'water', ply)\n"
    "    assert(audio.pcm_available() == true)\n"
    "    assert(ui.hide_widget('health', true) == true)\n"
    "    assert(ui.hide_widget('ammo', true) == true)\n"
    "    assert(ui.hide_widget('plasma_mod', true) == true)\n"
    "    assert(ui.hide_widget('no_such_widget', true) == false)\n"
    "    local mh, ms, sph, sps = ui.stock_mask()\n"
    "    assert(mh == 3 and ms == 0 and sph == 16 and sps == 0)\n"
    "    assert(ui.hide_widget('ammo', false) == true)\n"
    "    mh, ms, sph, sps = ui.stock_mask()\n"
    "    assert(mh == 1 and sph == 16)\n"
    "    ui.set_stock_mask({ hide_mask = 0x09, show_mask = 0x04, special_hide = 0x10, special_show = 0x02 })\n"
    "    ui.set_cursor(true)\n"
    "    local ux, uy, uact = ui.cursor()\n"
    "    assert(uact == true and math.abs(ux - 120) < 0.01 and math.abs(uy - 85) < 0.01)\n"
    "    ran = true\n"
    "end)\n";

int main(void)
{
    sh_script_engine eng;
    sh_script_player_engine peng;
    sh_script_camera_engine ceng;
    sh_script_weapon_engine weng;
    sh_script_audio_engine  aeng;
    sh_script_snapmap_engine smeng;
    sh_script_source src = { NULL, src_list, src_read, src_rel };
    sh_script_mod_desc mod = { "plat1", "Platform Test" };
    int nops;
    sh_script_handle h_ply, h_proj;

    memset(&eng, 0, sizeof eng);
    eng.resolve = f_resolve; eng.spawn_id = f_spawn_id; eng.kind = f_kind;
    eng.local_player = f_local_player;
    eng.slots = f_slots; eng.slot_spawn_id = f_slot_sid; eng.origin = f_origin;
    eng.game_time_ms = f_game_time_ms; eng.event = f_event;
    eng.is_class = f_is_class; eng.class_name = f_class_name;

    memset(&peng, 0, sizeof peng);
    peng.get_velocity = p_get_vel; peng.set_velocity = p_set_vel; peng.add_impulse = p_add_imp;
    peng.get_view_angles = p_get_ang;
    peng.get_water_level = p_get_water; peng.set_water_level = p_set_water;
    peng.set_gravity_vec = p_set_grav_vec; peng.set_gravity_scale = p_set_grav_scale; peng.get_gravity = p_get_grav;
    peng.get_move_type = p_get_mt; peng.set_noclip = p_set_noclip;
    peng.is_crouching = p_crouch; peng.is_on_ground = p_on_ground;

    memset(&ceng, 0, sizeof ceng);
    ceng.third_person_body = c_3p_body; ceng.set_fp_hands = c_set_fp; ceng.fp_reasons = c_fp_reasons;
    ceng.set_camera = c_set_cam; ceng.release_camera = c_rel_cam;
    ceng.reset_camera = c_rst_cam; ceng.fade_screen = c_fade; ceng.fade_letterbox = c_letterbox;

    weng.active_weapon = w_active; weng.give_weapon = w_give; weng.select_weapon = w_select;

    memset(&aeng, 0, sizeof aeng);
    aeng.id_from_string = a_id; aeng.post_event = a_post; aeng.stop_playing = a_stop_pid;
    aeng.state = a_get_state; aeng.rtpc = a_get_rtpc;
    aeng.stop_all = a_stop_all; aeng.set_rtpc = a_rtpc; aeng.set_state = a_state;
    aeng.set_switch = a_switch; aeng.register_obj = a_reg; aeng.unregister_obj = a_unreg;
    aeng.set_position = a_pos; aeng.entity_game_obj = a_ent_obj; aeng.pcm_available = a_pcm;

    smeng.link_encounter = sm_link; smeng.timeline_play = sm_play; smeng.timeline_stop = sm_stop;
    smeng.timeline_pause = sm_pause; smeng.timeline_resume = sm_resume;
    smeng.timeline_seek = sm_seek; smeng.timeline_elapsed = sm_elapsed;

    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 1; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].fp_hands = 1; g_ents[0].on_ground = 1;
    g_ents[1].id = 2; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_AI;
    g_ents[2].id = 3; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_OTHER; /* 3P body */
    g_ents[3].id = 4; g_ents[3].alive = 1; g_ents[3].kind = SH_SCRIPT_KIND_OTHER; /* timeline */
    g_ents[4].id = 5; g_ents[4].alive = 1; g_ents[4].kind = SH_SCRIPT_KIND_OTHER; /* encounter */
    g_ents[5].id = 6; g_ents[5].alive = 1; g_ents[5].kind = SH_SCRIPT_KIND_OTHER; /* projectile */
    g_ents[0].cls = "idPlayer";           g_ents[1].cls = "idAI2";
    g_ents[2].cls = "idAnimatedEntity";   g_ents[3].cls = "idTarget_Timeline";
    g_ents[4].cls = "idEncounterManager"; g_ents[5].cls = "idProjectile_Rocket";

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_register();
    ph_register_math();
    sh_script_net_register();
    /* Combat's projectile gravity and the player's are two rows of one name, each on its own handle kind. */
    sh_script_combat_register();
    sh_script_player_set_engine(&peng);  sh_script_player_register();
    sh_script_camera_set_engine(&ceng);  sh_script_camera_register();
    sh_script_weapon_set_engine(&weng);  sh_script_weapon_register();
    sh_script_hud_register();
    sh_script_audio_set_engine(&aeng);   sh_script_audio_register();
    sh_script_snapmap_set_engine(&smeng); sh_script_snapmap_register();

    /* Pure HUD gui viewport size reader checks (screenBounds + scaled virtual modes) */
    {
        uint8_t fake_gui[0x4F00];
        float gw = 0.0f, gh = 0.0f;
        int32_t bounds[4] = { 0, 0, 2560, 1440 };
        float virt[2] = { 640.0f, 480.0f };
        float scale[2] = { 0.5f, 0.5f };
        memset(fake_gui, 0, sizeof fake_gui);
        memcpy(fake_gui + SH_HUD_GUI_BOUNDS_OFF, bounds, sizeof bounds);
        CHECK(sh_script_hud_read_gui_size(fake_gui, &gw, &gh) == 1);
        CHECK(gw == 2560.0f && gh == 1440.0f);
        fake_gui[SH_HUD_GUI_FLAGS_OFF] = 1;
        memcpy(fake_gui + SH_HUD_GUI_VIRT_OFF, virt, sizeof virt);
        memcpy(fake_gui + SH_HUD_GUI_SCALE_OFF, scale, sizeof scale);
        CHECK(sh_script_hud_read_gui_size(fake_gui, &gw, &gh) == 1);
        CHECK(gw == 1280.0f && gh == 960.0f);
        sh_script_hud_set_screen_size(2560.0f, 1440.0f);
    }

    /* Pure K2 geometry, projection, idFont metrics, stock mask & cursor tests */
    {
        float v0[4], v1[4], v2[4], v3[4];
        sh_hud_draw_vert verts[200];
        uint16_t indices[600];
        int nv = 0, ni = 0;
        sh_camera_snapshot cam;
        float sx = 0.0f, sy = 0.0f, tw = 0.0f, th = 0.0f;
        int vis = 0, is_sp = 0;
        uint32_t bit = 0, el = 0x1D0337FFu, sp = 0x00000310u;

        /* Rotated quad: 90 deg CW around center (100, 100) for a 40x20 box */
        sh_script_hud_rotated_quad(80.0f, 90.0f, 40.0f, 20.0f, 90.0f, 0.0f, 0.0f, 1.0f, 1.0f, v0, v1, v2, v3);
        CHECK(fabsf(v0[0] - 110.0f) < 0.01f && fabsf(v0[1] - 80.0f) < 0.01f);
        CHECK(fabsf(v1[0] - 110.0f) < 0.01f && fabsf(v1[1] - 120.0f) < 0.01f);
        CHECK(fabsf(v2[0] - 90.0f)  < 0.01f && fabsf(v2[1] - 120.0f) < 0.01f);
        CHECK(fabsf(v3[0] - 90.0f)  < 0.01f && fabsf(v3[1] - 80.0f) < 0.01f);

        /* Line tessellation */
        CHECK(sh_script_hud_tessellate_line(0.0f, 0.0f, 100.0f, 0.0f, 4.0f, 0xFFFFFFFFu,
                                            verts, 200, indices, 600, &nv, &ni) == 1);
        CHECK(nv == 4 && ni == 6);
        CHECK(fabsf(verts[0].xyz[1] - 2.0f) < 0.01f && fabsf(verts[3].xyz[1] + 2.0f) < 0.01f);
        CHECK(sh_script_hud_tessellate_line(5.0f, 5.0f, 5.0f, 5.0f, 2.0f, 0xFFFFFFFFu,
                                            verts, 200, indices, 600, &nv, &ni) == 0);

        /* Circle tessellation (filled + stroked + clamping) */
        CHECK(sh_script_hud_tessellate_circle(50.0f, 50.0f, 20.0f, 1, 2.0f, 16, 0xFF00FF00u,
                                              verts, 200, indices, 600, &nv, &ni) == 1);
        CHECK(nv == 17 && ni == 48 && verts[0].color == 0xFF00FF00u);
        CHECK(sh_script_hud_tessellate_circle(50.0f, 50.0f, 20.0f, 0, 4.0f, 2, 0xFF00FF00u,
                                              verts, 200, indices, 600, &nv, &ni) == 1);
        CHECK(nv == 16 && ni == 48); /* segments clamped up to 8 */
        CHECK(sh_script_hud_tessellate_circle(50.0f, 50.0f, 0.0f, 1, 2.0f, 16, 0xFFFFFFFFu,
                                              verts, 200, indices, 600, &nv, &ni) == 0);

        /* Arc tessellation (stroked + wedge + zero-sweep rejection) */
        CHECK(sh_script_hud_tessellate_arc(50.0f, 50.0f, 30.0f, 0.0f, 90.0f, 4.0f, 10, 0xFFFF0000u,
                                           verts, 200, indices, 600, &nv, &ni) == 1);
        CHECK(nv == 22 && ni == 60);
        CHECK(sh_script_hud_tessellate_arc(50.0f, 50.0f, 30.0f, 0.0f, 90.0f, 30.0f, 10, 0xFFFF0000u,
                                           verts, 200, indices, 600, &nv, &ni) == 1);
        CHECK(nv == 12 && ni == 30);
        CHECK(sh_script_hud_tessellate_arc(50.0f, 50.0f, 30.0f, 45.0f, 45.0f, 4.0f, 10, 0xFFFF0000u,
                                           verts, 200, indices, 600, &nv, &ni) == 0);

        /* Camera projection (axis: forward=+X, left=+Y, up=+Z; fov_x=90, fov_y=90) */
        memset(&cam, 0, sizeof cam);
        cam.axis[0] = 1.0f; cam.axis[4] = 1.0f; cam.axis[8] = 1.0f;
        cam.fov_x = 90.0f; cam.fov_y = 90.0f; cam.valid = 1;
        {
            float p_center[3] = { 100.0f, 0.0f, 0.0f };
            float p_off[3]    = { 100.0f, -200.0f, 0.0f };
            float p_back[3]   = { -10.0f, 0.0f, 0.0f };
            CHECK(sh_script_hud_project_point(&cam, 2560.0f, 1440.0f, p_center, &sx, &sy, &vis) == 1);
            CHECK(vis == 1 && fabsf(sx - 1280.0f) < 0.5f && fabsf(sy - 720.0f) < 0.5f);
            CHECK(sh_script_hud_project_point(&cam, 2560.0f, 1440.0f, p_off, &sx, &sy, &vis) == 1);
            CHECK(vis == 0 && sx > 2560.0f);
            CHECK(sh_script_hud_project_point(&cam, 2560.0f, 1440.0f, p_back, &sx, &sy, &vis) == 0);
        }

        /* Text measurement (mono + color codes + newlines, and proportional glyph provider) */
        sh_script_hud_set_glyph_provider(fake_glyph_adv, 16.0f);
        sh_script_hud_measure_text("^2HELLO\n^7W", 1.0f, 0, &tw, &th);
        CHECK(fabsf(tw - 40.0f) < 0.01f && fabsf(th - 32.0f) < 0.01f);
        sh_script_hud_measure_text("IM", 2.0f, 1, &tw, &th);
        CHECK(fabsf(tw - 36.0f) < 0.01f && fabsf(th - 32.0f) < 0.01f);

        /* Widget bit lookup */
        CHECK(sh_script_hud_widget_bit("reticle", &bit, &is_sp) == 1 && bit == 8u && is_sp == 0);
        CHECK(sh_script_hud_widget_bit("crosshair", &bit, &is_sp) == 1 && bit == 8u && is_sp == 0);
        CHECK(sh_script_hud_widget_bit("plasma_mod", &bit, &is_sp) == 1 && bit == 16u && is_sp == 1);
        CHECK(sh_script_hud_widget_bit("unknown_xyz", &bit, &is_sp) == 0);

        /* Seed test camera & cursor for Lua tests */
        sh_script_hud_set_test_camera(&cam);
        sh_script_hud_set_cursor_pos(120.0f, 85.0f);
        sh_script_hud_apply_stock_masks(&el, &sp);
        CHECK(el == 0x1D0337FFu && sp == 0x00000310u);
    }

    /* Pure Audio Wwise coordinate transform & entity 0 mapping checks */
    {
        float pos[3] = { 1.0f, 2.0f, 3.0f }, fwd[3] = { 4.0f, 5.0f, 6.0f }, up[3] = { 7.0f, 8.0f, 9.0f };
        float sp[9];
        sh_script_audio_to_wwise_pos(pos, fwd, up, sp);
        CHECK(sp[0] == 1.0f && sp[1] == 3.0f && sp[2] == 2.0f);
        CHECK(sp[3] == 4.0f && sp[4] == 6.0f && sp[5] == 5.0f);
        CHECK(sp[6] == 7.0f && sp[7] == 9.0f && sp[8] == 8.0f);
        CHECK(sh_script_audio_entity_obj_id(0) == SH_AUDIO_GAMEOBJ_ENT0);
        CHECK(sh_script_audio_entity_obj_id(0) != 0);
        CHECK(sh_script_audio_entity_obj_id(42) == 42u);
        CHECK(sh_script_audio_entity_obj_id(0x3FFF) == SH_AUDIO_GAMEOBJ_GLOBAL);
        CHECK(sh_script_audio_entity_obj_id(0x4000) == SH_AUDIO_GAMEOBJ_GLOBAL);
        CHECK(sh_script_audio_entity_obj_id(-1) == SH_AUDIO_GAMEOBJ_GLOBAL);
    }

    g_src = k_script;

    CHECK(sh_script_map_start(&mod, 1, &src, 42, 0.0) == 1);
    sh_script_combat_reset();
    h_proj = sh_script_handles_add_named(0, 6, "mods/plat1/proj/test_rocket", NULL);
    sh_script_combat_note_launch(6, h_proj, 0);
    CHECK(sh_script_handles_add_named(0, 2, "mods/plat1/ai/test_imp", NULL) != 0);
    CHECK(sh_script_handles_add_named(0, 4, "mods/plat1/logic/test_timeline", NULL) != 0);
    sh_script_tick(1.0, 0.016);
    /* Typed handles: every spawn handler ran to its end, and a handle's kind was read once (at most one question
     * per kind for each of the four entities the script touched), not once per call. */
    CHECK(g_ents[3].tl_playing == 1);
    CHECK(g_class_reads > 0 && g_class_reads <= 4 * SH_API_KIND_COUNT);

    /* Verify script stayed running cleanly (zero stop lines!) */
    CHECK(sh_script_status("plat1") == SH_SCRIPT_RUNNING);
    if (sh_script_status("plat1") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("plat1");
        printf("STOP LINE: %s\n", sl ? sl : "(none)");
        free(sl);
    }

    /* Pillar 3 checks: player velocity routed to peng (not event), impulse, gravity, is_on_ground, cmd aliases;
     * noclip through the engine's switch and the view angles through the game's setViewAngles event */
    CHECK(g_ai_vel_event_called == 0);
    CHECK(fabsf(g_ents[0].vel[0] - 15.0f) < 0.01f && fabsf(g_ents[0].vel[1] - 20.0f) < 0.01f && fabsf(g_ents[0].vel[2] - 32.0f) < 0.01f);
    CHECK(fabsf(g_ents[0].water - 0.85f) < 0.01f);
    CHECK(fabsf(g_ents[0].grav[2] + 400.0f) < 0.01f);
    CHECK(fabsf(g_proj_grav_z + 800.0f) < 0.01f);
    CHECK(g_ents[0].move_type == sh_script_player_move_type_id("noclip"));
    CHECK(fabsf(g_ents[0].ang[0] - 15.0f) < 0.01f && fabsf(g_ents[0].ang[1] - 90.0f) < 0.01f);

    /* Pillar 9 checks before ucmd test modifies g_last_rtpc/g_last_audio_obj */
    CHECK(g_last_audio_obj == SH_AUDIO_GAMEOBJ_ENT0);
    CHECK(g_naudio_reg == 2 && g_audio_reg_objs[0] == SH_AUDIO_GAMEOBJ_ENT0 && g_audio_reg_objs[1] == 50001);
    CHECK(strcmp(g_last_rtpc, "combat_intensity") == 0 && fabsf(g_last_rtpc_val - 75.0f) < 0.01f);
    CHECK(g_last_state_g == a_id("music_state") && g_last_state_s == a_id("combat_heavy"));
    CHECK(strcmp(g_last_sw_g, "footstep") == 0 && strcmp(g_last_sw_s, "water") == 0);

    /* Every engine button has a name, a bit the engine names twice answers to both, and bit 31 is not lost. */
    CHECK(sh_script_player_button_bit("QUICK_0") == 0x00800000u);
    CHECK(sh_script_player_button_bit("BUTTON_TAUNT_0") == sh_script_player_button_bit("quick_0"));
    CHECK(sh_script_player_button_bit("QUICK_3") == 0x04000000u);
    CHECK(sh_script_player_button_bit("WEAP_SIDEARM") == sh_script_player_button_bit("TAUNT_3"));
    CHECK(sh_script_player_button_bit("MP_SCOREBOARD") == sh_script_player_button_bit("RELOAD"));
    CHECK(sh_script_player_button_bit("NEXT_QUICK_ITEM") == 0x08000000u);
    CHECK(sh_script_player_button_bit("PREV_QUICK_ITEM") == 0x10000000u);
    CHECK(sh_script_player_button_bit("INVENTORY") == 0x20000000u);
    CHECK(sh_script_player_button_bit("ACTIVATE_ABILITY") == 0x40000000u);
    CHECK(sh_script_player_button_bit("MOVEUP") == 0x80000000u);
    CHECK(sh_script_player_button_bit("TAUNT_4") == 0);

    /* cmd:set_button / cmd:clear_button & weapon.lua secondary_fire on its default button (ALTFIRE, not MELEE) */
    h_ply = sh_script_handles_find(1, NULL);
    CHECK(h_ply != 0);
    {
        int fwd = 127, right = 0, up = 0, inh = 0;
        uint32_t btns = sh_script_player_button_bit("PRIMARY");
        sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
        CHECK((btns & sh_script_player_button_bit("PRIMARY")) == 0);
        CHECK((btns & sh_script_player_button_bit("ZOOM")) != 0);
        /* MELEE (bit 2) must NOT trigger weapon.lua secondary_fire */
        btns = sh_script_player_button_bit("MELEE");
        sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
        CHECK(strcmp(g_last_rtpc, "combat_intensity") == 0);
        /* ALTFIRE (bit 4) MUST trigger weapon.lua secondary_fire */
        btns = sh_script_player_button_bit("ALTFIRE");
        sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
        CHECK(strcmp(g_last_rtpc, "alt_fired") == 0 && fabsf(g_last_rtpc_val - 1.0f) < 0.01f);
    }

    /* Pillar 4 checks */
    CHECK(g_ents[0].fp_hands == 0);
    CHECK(fabsf(g_ents[0].fade_dur - 0.5f) < 0.01f);

    /* Pillar 5 checks: on.weapon_fire suppresses on return false, allows other weapons, passes info */
    CHECK(strcmp(g_ents[0].given, "weapon/player/test_blade") == 0);
    CHECK(strcmp(g_ents[0].weapon, "weapon/player/test_blade") == 0);
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/test_blade") == 0);
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/shotgun") == 1);

    /* Pillar 6 + K2 checks: ops include RECT, IMAGE_ROT, LINE, CIRCLE, ARC, TEXT from both raw hud.* and hud.lua kit */
    {
        sh_hud_op k2_ops[64];
        int has_rot = 0, has_line = 0, has_circle = 0, has_arc = 0, has_text = 0, i;
        int own_image = 0, game_image = 0, images = 0;
        uint32_t el = 0x1D0337FFu, sp = 0x00000310u;
        uint32_t mh = 0, ms = 0, sph = 0, sps = 0;
        nops = sh_script_hud_copy_ops(k2_ops, 64);
        CHECK(nops >= 20);
        for (i = 0; i < nops; i++) {
            if (k2_ops[i].kind == SH_HUD_OP_IMAGE_ROT) has_rot = 1;
            /* a plain material name is this mod's own; native(...) names one of the game's; an empty one draws nothing */
            if (k2_ops[i].kind == SH_HUD_OP_IMAGE_ROT && strcmp(k2_ops[i].text, "mods/plat1/hud/icon") == 0) own_image = 1;
            if (k2_ops[i].kind == SH_HUD_OP_IMAGE) {
                images++;
                if (strcmp(k2_ops[i].text, "textures/guis/stock_icon") == 0) game_image = 1;
            }
            if (k2_ops[i].kind == SH_HUD_OP_LINE)      has_line = 1;
            if (k2_ops[i].kind == SH_HUD_OP_CIRCLE)    has_circle = 1;
            if (k2_ops[i].kind == SH_HUD_OP_ARC)       has_arc = 1;
            if (k2_ops[i].kind == SH_HUD_OP_TEXT && strcmp(k2_ops[i].text, "SOULS HUD") == 0) has_text = 1;
        }
        CHECK(has_rot && has_line && has_circle && has_arc && has_text);
        CHECK(own_image && game_image && images == 1);
        /* Stock HUD mask active from ui.set_stock_mask(
                                          { hide_mask = 0x09, show_mask = 0x04, special_hide = 0x10, special_show = 0x02 }) + reticle hide_stock (bit 8 already set) */
        sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
        CHECK((mh & 0x09u) == 0x09u && ms == 0x04u && sph == 0x10u && sps == 0x02u);
        sh_script_hud_apply_stock_masks(&el, &sp);
        CHECK((el & 0x09u) == 0u && (el & 0x04u) == 0x04u);
        CHECK((sp & 0x10u) == 0u && (sp & 0x02u) == 0x02u);
        /* Play-mode interactive cursor is active before map_end */
        CHECK(sh_script_hud_cursor_enabled() == 1);
    }
    CHECK(sh_script_draw3d_line_count() == 14);
    CHECK(sh_script_draw3d_line_depth(0) == 1);
    CHECK(sh_script_draw3d_line_depth(1) == 0);

    /* Pillar 10 check: on.before_snapmap_action cancels voice action and allows other actions */
    CHECK(sh_script_snapmap_action_check(4, 1, "voice_node", "idSnapMapAction_Voice", "Hello Marine") == 0);
    CHECK(sh_script_snapmap_action_check(4, 1, "other_node", "idSnapMapAction_Relay", "") == 1);

    /* STRICT MAP ISOLATION: map_end must clear hooks, HUD ops, draw3d lines, stock masks, play cursor, and audio */
    sh_script_map_end();
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_HUD_PAINT));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_SNAPMAP_ACTION));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_FIRE));
    CHECK(sh_script_hud_op_count() == 0);
    CHECK(sh_script_hud_cursor_enabled() == 0);
    {
        uint32_t mh = 1, ms = 1, sph = 1, sps = 1;
        sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
        CHECK(mh == 0 && ms == 0 && sph == 0 && sps == 0);
    }
    CHECK(sh_script_draw3d_line_count() == 0);
    CHECK(g_naudio_stopped == 1 && g_audio_stopped_ids[0] == 101);
    CHECK(g_naudio_unreg == 2 && g_audio_unreg_objs[0] == 50001 && g_audio_unreg_objs[1] == SH_AUDIO_GAMEOBJ_ENT0);

    /* Every successful hide must survive the other owners closing, including owner 33. */
    {
        sh_script_mod_desc owners[33];
        char salts[33][16];
        uint32_t hide, show, sp_hide, sp_show;
        for (int i = 0; i < 33; i++) {
            snprintf(salts[i], sizeof salts[i], "hud%02d", i);
            owners[i] = (sh_script_mod_desc){ salts[i], "HUD test" };
        }
        g_src = "api = 1\non.map_start(function() assert(ui.hide_widget('reticle', true)) end)\n";
        int nowners = sh_script_map_start(owners, 33, &src, 43, 0.0);
        CHECK(nowners == 33);
        if (nowners != 33) {
            char *why = sh_script_stop_line_dup(salts[0]);
            printf("owners running: %d, first: %s\n", nowners, why ? why : "none");
            free(why);
        }
        for (int i = 0; i < 32; i++) sh_script_hud_clear_owner(salts[i]);
        sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
        CHECK(hide == 8u);
        sh_script_map_end();
        sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
        CHECK(hide == 0);
    }
    if (g_fail) return 1;
    printf("script_platform_api_test: ok\n");
    return 0;
}
