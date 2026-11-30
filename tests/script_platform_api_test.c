/* script_platform_api_test.c -- offline pure-C unit tests for Phases 3-5
 * of the DOOM 2016 Engine API and Lua Domain Kits:
 *   - Pillar 3: Player physics, water swimming, impulses, gravity, move_type, view_angles
 *   - Pillar 4: Camera overrides, third_person_body, set_fp_hands, set_camera, fade_screen
 *   - Pillar 5: Scripted weapons (SWEP), weapon.lua kit, active/give/select_weapon
 *   - Pillar 6: Renderer-agnostic 2D HUD (on.hud_paint) + 3D Play draw3d.*
 *   - Pillar 9: Wwise audio (post_event/stop_playing/rtpc/state/switch/register_obj)
 *               + automatic map-end teardown of tracked playing IDs & game objects
 *   - Pillar 10: on.snapmap_action cancel, timeline play/pause/resume/seek/elapsed,
 *               link_encounter
 *   - Domain Kits: require("weapon"), require("player"), require("enemy")
 *   - Strict Map Isolation: zero bleed after sh_script_map_end(). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_api_player.h"
#include "script/script_api_camera.h"
#include "script/script_api_weapon.h"
#include "script/script_api_hud.h"
#include "script/script_api_audio.h"
#include "script/script_api_snapmap.h"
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
} fake_ent;

static fake_ent g_ents[6];
static int g_audio_stopped_ids[16], g_naudio_stopped;
static uint64_t g_audio_unreg_objs[16]; static int g_naudio_unreg;
static char g_last_rtpc[32]; static float g_last_rtpc_val;
static uint32_t g_last_state_g, g_last_state_s;
static char g_last_sw_g[32], g_last_sw_s[32];
static uint32_t g_next_pid = 100;

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 6; i++) if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}
static uint32_t f_spawn_id(void *e) { return e ? ((fake_ent *)e)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *e) { return e ? ((fake_ent *)e)->kind : SH_SCRIPT_KIND_GONE; }
static int f_slots(void) { return 6; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 6 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_origin(void *e, float out[3]) { memcpy(out, ((fake_ent *)e)->pos, 12); return 1; }
static int f_game_time_ms(int *ms) { *ms = 5000; return 1; }

/* Player fake ops */
static int p_get_vel(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->vel, 12); return 1; }
static int p_set_vel(void *e, const float v[3]) { memcpy(((fake_ent *)e)->vel, v, 12); return 1; }
static int p_add_imp(void *e, const float v[3]) {
    fake_ent *f = (fake_ent *)e;
    f->vel[0] += v[0]; f->vel[1] += v[1]; f->vel[2] += v[2];
    return 1;
}
static int p_get_ang(void *e, float o[3]) { memcpy(o, ((fake_ent *)e)->ang, 12); return 1; }
static int p_set_ang(void *e, const float v[3]) { memcpy(((fake_ent *)e)->ang, v, 12); return 1; }
static int p_get_water(void *e, float *w) { *w = ((fake_ent *)e)->water; return 1; }
static int p_set_water(void *e, float w) { ((fake_ent *)e)->water = w; return 1; }
static int p_set_grav_vec(void *e, const float g[3]) { memcpy(((fake_ent *)e)->grav, g, 12); return 1; }
static int p_set_grav_scale(void *e, float s) { (void)e; (void)s; return 1; }
static int p_get_grav(void *e, float g[3], float *s) { memcpy(g, ((fake_ent *)e)->grav, 12); if (s) *s = 1.0f; return 1; }
static int p_get_mt(void *e, int *mt) { *mt = ((fake_ent *)e)->move_type; return 1; }
static int p_set_mt(void *e, int mt) { ((fake_ent *)e)->move_type = mt; return 1; }
static int p_crouch(void *e, int *out) { (void)e; *out = 0; return 1; }
static int p_on_ground(void *e, int *out) { *out = ((fake_ent *)e)->on_ground; return 1; }

/* Camera fake ops */
static void *c_3p_body(void *e) { (void)e; return &g_ents[2]; }
static int c_set_fp(void *e, int on) { ((fake_ent *)e)->fp_hands = on; return 1; }
static int c_set_cam(void *e, void *cam) { ((fake_ent *)e)->cam_ent = cam; return 1; }
static int c_rel_cam(void *e, void *cam) { if (((fake_ent *)e)->cam_ent == cam) ((fake_ent *)e)->cam_ent = NULL; return 1; }
static int c_rst_cam(void *e) { ((fake_ent *)e)->cam_ent = NULL; return 1; }
static int c_fade(void *e, float dur, const float from_rgba[4], const float to_rgba[4], float hold) {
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
static uint32_t a_post(uint32_t ev, uint64_t obj) { (void)ev; (void)obj; return ++g_next_pid; }
static int a_stop_pid(uint32_t pid, int fade) { (void)fade; if (g_naudio_stopped < 16) g_audio_stopped_ids[g_naudio_stopped++] = (int)pid; return 1; }
static int a_stop_all(uint64_t obj) { (void)obj; return 1; }
static int a_rtpc(const char *n, float v, uint64_t o, int f) { (void)o; (void)f; strncpy_s(g_last_rtpc, 32, n, _TRUNCATE); g_last_rtpc_val = v; return 1; }
static int a_state(uint32_t g, uint32_t s) { g_last_state_g = g; g_last_state_s = s; return 1; }
static int a_switch(const char *g, const char *s, uint64_t o) { (void)o; strncpy_s(g_last_sw_g, 32, g, _TRUNCATE); strncpy_s(g_last_sw_s, 32, s, _TRUNCATE); return 1; }
static int a_reg(uint64_t o, uint32_t fl) { (void)o; (void)fl; return 1; }
static int a_unreg(uint64_t o) { if (g_naudio_unreg < 16) g_audio_unreg_objs[g_naudio_unreg++] = o; return 1; }
static int a_pos(uint64_t o, const float p[3], const float f[3], const float u[3]) { (void)o; (void)p; (void)f; (void)u; return 1; }
static uint64_t a_ent_obj(void *e) { return ((fake_ent *)e)->id; }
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

static const char *k_script =
    "api = 1\n"
    "local weapon = require('weapon')\n"
    "local player = require('player')\n"
    "local enemy = require('enemy')\n"
    "assert(type(weapon.register) == 'function')\n"
    "assert(type(player.third_person_camera) == 'function')\n"
    "assert(type(player.water_volume) == 'function')\n"
    "assert(type(enemy.bind) == 'function')\n"
    "local ran = false\n"
    "on.hud_paint('test_hud', function(hud)\n"
    "    hud.rect(10, 20, 100, 30, {1, 0, 0, 0.8})\n"
    "    hud.bar(10, 60, 200, 14, 0.5, {0, 1, 0, 1})\n"
    "    hud.text(10, 90, 'SOULS HUD', {1, 1, 1, 1}, 1.5)\n"
    "end)\n"
    "on.snapmap_action('gate_voice', function(act, inv, info)\n"
    "    if info.class == 'idSnapMapAction_Voice' then return false end\n"
    "end)\n"
    "on.map_start(function()\n"
    "    local ply = players()[1]\n"
    "    assert(ply ~= nil)\n"
    "    ply:add_impulse({5, 0, 2})\n"
    "    ply:set_water_level(0.85)\n"
    "    ply:set_gravity({0, 0, -400})\n"
    "    ply:set_move_type('noclip')\n"
    "    ply:set_view_angles(15, 90, 0)\n"
    "    ply:set_fp_hands(false)\n"
    "    ply:fade_screen(0.5, {0, 0, 0, 0}, {0, 0, 0, 1}, 0)\n"
    "    ply:give_weapon(native('weapon/player/test_blade'))\n"
    "    ply:select_weapon(native('weapon/player/test_blade'))\n"
    "    assert(ply:active_weapon() == 'weapon/player/test_blade')\n"
    "    assert(ply:third_person_body() ~= nil)\n"
    "    draw3d.line({0,0,0}, {1,2,3}, {1,0,0,1})\n"
    "    draw3d.box({0,0,0}, {1,1,1}, {0,1,0,1})\n"
    "    local pid = audio.post_event('play_test_sfx', ply)\n"
    "    assert(pid > 100)\n"
    "    audio.set_rtpc('combat_intensity', 75.0)\n"
    "    audio.set_state('music_state', 'combat_heavy')\n"
    "    audio.set_switch('footstep', 'water', ply)\n"
    "    audio.register_obj(9001)\n"
    "    assert(audio.pcm_available() == true)\n"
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
    sh_hud_op ops[16];
    int nops;

    memset(&eng, 0, sizeof eng);
    eng.resolve = f_resolve; eng.spawn_id = f_spawn_id; eng.kind = f_kind;
    eng.slots = f_slots; eng.slot_spawn_id = f_slot_sid; eng.origin = f_origin;
    eng.game_time_ms = f_game_time_ms;

    memset(&peng, 0, sizeof peng);
    peng.get_velocity = p_get_vel; peng.set_velocity = p_set_vel; peng.add_impulse = p_add_imp;
    peng.get_view_angles = p_get_ang; peng.set_view_angles = p_set_ang;
    peng.get_water_level = p_get_water; peng.set_water_level = p_set_water;
    peng.set_gravity_vec = p_set_grav_vec; peng.set_gravity_scale = p_set_grav_scale; peng.get_gravity = p_get_grav;
    peng.get_move_type = p_get_mt; peng.set_move_type = p_set_mt;
    peng.is_crouching = p_crouch; peng.is_on_ground = p_on_ground;

    memset(&ceng, 0, sizeof ceng);
    ceng.third_person_body = c_3p_body; ceng.set_fp_hands = c_set_fp;
    ceng.set_camera = c_set_cam; ceng.release_camera = c_rel_cam;
    ceng.reset_camera = c_rst_cam; ceng.fade_screen = c_fade; ceng.fade_letterbox = c_letterbox;

    weng.active_weapon = w_active; weng.give_weapon = w_give; weng.select_weapon = w_select;

    aeng.id_from_string = a_id; aeng.post_event = a_post; aeng.stop_playing = a_stop_pid;
    aeng.stop_all = a_stop_all; aeng.set_rtpc = a_rtpc; aeng.set_state = a_state;
    aeng.set_switch = a_switch; aeng.register_obj = a_reg; aeng.unregister_obj = a_unreg;
    aeng.set_position = a_pos; aeng.entity_game_obj = a_ent_obj; aeng.pcm_available = a_pcm;

    smeng.link_encounter = sm_link; smeng.timeline_play = sm_play; smeng.timeline_stop = sm_stop;
    smeng.timeline_pause = sm_pause; smeng.timeline_resume = sm_resume;
    smeng.timeline_seek = sm_seek; smeng.timeline_elapsed = sm_elapsed;

    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 1; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].fp_hands = 1;
    g_ents[1].id = 2; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_AI;
    g_ents[2].id = 3; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_OTHER; /* 3P body */
    g_ents[3].id = 4; g_ents[3].alive = 1; g_ents[3].kind = SH_SCRIPT_KIND_OTHER; /* timeline */
    g_ents[4].id = 5; g_ents[4].alive = 1; g_ents[4].kind = SH_SCRIPT_KIND_OTHER; /* encounter */

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_entity_register();
    sh_script_api_world_register();
    sh_script_player_set_engine(&peng);  sh_script_player_register();
    sh_script_camera_set_engine(&ceng);  sh_script_camera_register();
    sh_script_weapon_set_engine(&weng);  sh_script_weapon_register();
    sh_script_hud_register();
    sh_script_audio_set_engine(&aeng);   sh_script_audio_register();
    sh_script_snapmap_set_engine(&smeng); sh_script_snapmap_register();

    g_src = k_script;

    CHECK(sh_script_map_start(&mod, 1, &src, 42, 0.0) == 1);
    sh_script_tick(1.0, 0.016);

    /* Verify script stayed running cleanly (zero stop lines!) */
    CHECK(sh_script_status("plat1") == SH_SCRIPT_RUNNING);
    if (sh_script_status("plat1") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("plat1");
        printf("STOP LINE: %s\n", sl ? sl : "(none)");
        free(sl);
    }

    /* Pillar 3 checks */
    CHECK(fabsf(g_ents[0].vel[0] - 5.0f) < 0.01f && fabsf(g_ents[0].vel[2] - 2.0f) < 0.01f);
    CHECK(fabsf(g_ents[0].water - 0.85f) < 0.01f);
    CHECK(fabsf(g_ents[0].grav[2] + 400.0f) < 0.01f);
    CHECK(g_ents[0].move_type == sh_script_player_move_type_id("noclip"));
    CHECK(fabsf(g_ents[0].ang[0] - 15.0f) < 0.01f && fabsf(g_ents[0].ang[1] - 90.0f) < 0.01f);

    /* Pillar 4 checks */
    CHECK(g_ents[0].fp_hands == 0);
    CHECK(fabsf(g_ents[0].fade_dur - 0.5f) < 0.01f);

    /* Pillar 5 checks */
    CHECK(strcmp(g_ents[0].given, "weapon/player/test_blade") == 0);
    CHECK(strcmp(g_ents[0].weapon, "weapon/player/test_blade") == 0);

    /* Pillar 6 checks: 1 rect + 2 bar rects + 1 text = 4 HUD ops; 1 line + 12 box lines = 13 3D lines */
    CHECK(sh_script_hud_op_count() == 4);
    nops = sh_script_hud_copy_ops(ops, 16);
    CHECK(nops == 4 && ops[0].kind == SH_HUD_OP_RECT && ops[3].kind == SH_HUD_OP_TEXT);
    CHECK(strcmp(ops[3].text, "SOULS HUD") == 0);
    CHECK(sh_script_draw3d_line_count() == 13);

    /* Pillar 9 checks */
    CHECK(strcmp(g_last_rtpc, "combat_intensity") == 0 && fabsf(g_last_rtpc_val - 75.0f) < 0.01f);
    CHECK(g_last_state_g == a_id("music_state") && g_last_state_s == a_id("combat_heavy"));
    CHECK(strcmp(g_last_sw_g, "footstep") == 0 && strcmp(g_last_sw_s, "water") == 0);

    /* Pillar 10 check: on.snapmap_action cancels voice action and allows other actions */
    CHECK(sh_script_snapmap_action_check(4, 1, "voice_node", "idSnapMapAction_Voice", "Hello Marine") == 0);
    CHECK(sh_script_snapmap_action_check(4, 1, "other_node", "idSnapMapAction_Relay", "") == 1);

    /* STRICT MAP ISOLATION: map_end must clear hooks, HUD ops, draw3d lines, and stop/unregister audio */
    sh_script_map_end();
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_HUD_PAINT));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_SNAPMAP_ACTION));
    CHECK(sh_script_hud_op_count() == 0);
    CHECK(sh_script_draw3d_line_count() == 0);
    CHECK(g_naudio_stopped == 1 && g_audio_stopped_ids[0] == 101);
    CHECK(g_naudio_unreg == 1 && g_audio_unreg_objs[0] == 9001);

    if (g_fail) return 1;
    printf("script_platform_api_test: ok\n");
    return 0;
}
