/* script_weapon_hands_test.c -- offline pure-C unit tests for Phase 4 Lane P2:
 *   - 1P idHands action/anim triggers (ply:hands_play_action) & state reflection (ply:hands_state)
 *   - Named submesh show/hide (ply:weapon_set_submesh) across slots + automatic map_end restore
 *   - Clip/reserve/named ammo reflection (ply:weapon_ammo / ply:set_weapon_ammo)
 *   - Weapon variant/mod swap (ply:swap_weapon_variant) with ammo preservation, submeshes & action
 *   - World-space muzzle pose (ply:weapon_muzzle_pos)
 *   - Typed-handle wrong-kind refusal (all 7 player methods raise on idAI2 handle)
 *   - Mandatory map_end teardown (sh_script_weapon_reset clears hands & restores submeshes)
 *   - Upgraded require("weapon") Benchmark B kit: multi-mod cycling, submesh toggling, variant
 *     decl swapping, heat/overheat & charge meters, custom HUD reticle + automatic stock reticle
 *     hide/restore on weapon switch, and K3 combat.damage_hit integration. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/physics/physics.h"
#include "script/api/net/script_api_net.h"
#include "script/api/player/script_api_player.h"
#include "script/api/weapon/script_api_weapon.h"
#include "script/api/ui/script_api_hud.h"
#include "script/api/render/script_api_combat.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

typedef struct fake_submesh {
    int  slot;
    char name[64];
    int  visible;
} fake_submesh;

typedef struct fake_ent {
    uint32_t id;
    int alive, kind;
    const char *cls;
    float pos[3];
    /* Weapon & hands state */
    char weapon[128];
    char given[128];
    int  hands_state_id;
    int  hands_pending_action;
    int  hands_clear_calls;
    int  last_req_kind;
    int  last_custom_anim;
    int  last_custom_wep_anim;
    char hands_subweb[64];
    char hands_node[64];
    int  last_web_flags;
    int  last_web_blend;
    int  swap_count;
    int  last_swap_instant;
    int  last_swap_give;
    int  last_swap_take_old;
    int  clip_ammo;
    int  clip_max;
    int  reserve_ammo;
    int  reserve_max;
    int  shells_ammo;
    int  shells_max;
    float muzzle_pos[3];
    float muzzle_fwd[3];
    fake_submesh meshes[8];
    int nmeshes;
    /* Weapon state & removal tracking */
    sh_weapon_state_info weap_state;
    char removed_weapon[128];
    int  remove_calls;
    /* Inventory, perks, deferred non-instant swap tracking */
    char inv_weapons[8][128];
    int  ninv_weapons;
    char avail_perks[8][128];
    int  navail_perks;
    char active_perks[8][128];
    int  nactive_perks;
    int  defer_noninstant_swap;
    int  fail_ammo_for;
    int  ammo_for_calls;
    char last_ammo_for_wep[128];
    int  last_ammo_for_clip;
    int  last_ammo_for_reserve;
    float hp;
    int   report_hp;
    int   spin_calls;
    float last_spin_dps;
    float last_spin_target;
    float water_level;
    float vel[3];
    float kick[4];
    int   kick_active;
} fake_ent;

static fake_ent g_ents[4];
static int g_game_ms = 1000;
static int g_dmg_calls = 0;
static float g_dmg_last_amount = 0.0f;
static char g_dmg_last_decl[128];
static char g_dmg_last_gore[128];
static float g_dmg_last_dir[3];
static int   g_trace_calls = 0;
static float g_trace_last_from[3];
static float g_trace_last_to[3];
static int   g_emp_stun_calls = 0;
static int   g_emp_stun_last_enable = -1;
static int   g_emp_stun_last_fx = -1;
static void *g_emp_stun_last_ai = NULL;

static int c_emp_stun(void *ai, int enable, int fx)
{
    g_emp_stun_calls++;
    g_emp_stun_last_ai = ai;
    g_emp_stun_last_enable = enable;
    g_emp_stun_last_fx = fx;
    return 1;
}

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < 4; i++) if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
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
static int f_slots(void) { return 4; }
static uint32_t f_slot_sid(int n) { return (n >= 0 && n < 4 && g_ents[n].alive) ? g_ents[n].id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_origin(void *e, float out[3]) { memcpy(out, ((fake_ent *)e)->pos, 12); return 1; }
static int f_game_time_ms(int *ms) { *ms = g_game_ms; return 1; }
static void *g_fake_local_ply = NULL;
static void *f_local_player(void) { return g_fake_local_ply; }
static int g_fake_local_vk_mask = 0; /* bit 0: LSHIFT(0xA0), bit 1: SPACE(0x20) */
static int p_key_down(int vk)
{
    if (vk == 0xA0 || vk == 0x10) return (g_fake_local_vk_mask & 1) != 0;
    if (vk == 0x20) return (g_fake_local_vk_mask & 2) != 0;
    return 0;
}
static int p_set_water_w(void *e, float w) { ((fake_ent *)e)->water_level = w; return 1; }
static int p_get_water_w(void *e, float *w) { *w = ((fake_ent *)e)->water_level; return 1; }
static int p_add_imp_w(void *e, const float v[3], int body, const float *point) {
    (void)body; (void)point;
    fake_ent *f = (fake_ent *)e;
    f->vel[0] += v[0]; f->vel[1] += v[1]; f->vel[2] += v[2];
    return 1;
}
static int p_get_ang_w(void *e, float o[3]) { o[0] = 0.0f; o[1] = 0.0f; o[2] = 0.0f; (void)e; return 1; }
static int p_set_kick_w(void *e, int act, float p, float y, float r, float fov) {
    fake_ent *f = (fake_ent *)e;
    f->kick_active = act;
    f->kick[0] = p; f->kick[1] = y; f->kick[2] = r; f->kick[3] = fov;
    return 1;
}
static int p_get_kick_w(void *e, float out[4]) {
    memcpy(out, ((fake_ent *)e)->kick, 16);
    return 1;
}
static int p_on_ground_w(void *e, int *out) { (void)e; *out = 1; return 1; }
static int p_crouch_w(void *e, int *out) { (void)e; *out = 0; return 1; }

static uint8_t g_fake_sent_mod_pkts[16];
static int     g_fake_nsent_mod_pkts = 0;
static uint8_t g_fake_peer1_mods = 0;
static int f_send_mods(uint8_t m)
{
    if (g_fake_nsent_mod_pkts < 16) g_fake_sent_mod_pkts[g_fake_nsent_mod_pkts++] = m;
    return 1;
}
static uint8_t f_peer_mods(int peer) { return peer == 1 ? g_fake_peer1_mods : 0; }
static int f_player_peer(void *ply)
{
    if (ply == &g_ents[0]) return -1;
    if (ply == &g_ents[2]) return 1;
    return -2;
}
static void f_ensure_recv(void) {}

static int f_trace(const float from[3], const float to[3], uint32_t ignore_sid, sh_script_trace *out)
{
    (void)ignore_sid;
    g_trace_calls++;
    if (from) memcpy(g_trace_last_from, from, 12);
    if (to)   memcpy(g_trace_last_to, to, 12);
    if (!out) return 0;
    out->fraction = 0.5f;
    out->end[0] = 200.0f; out->end[1] = 0.0f; out->end[2] = 54.0f;
    out->normal[0] = -1.0f; out->normal[1] = 0.0f; out->normal[2] = 0.0f;
    out->hit_spawn_id = g_ents[1].id; /* hit the imp */
    return 1;
}

static void *c_decl(const char *type, const char *name)
{
    static char s_decl_bufs[8][128];
    static int s_decl_idx = 0;
    char *slot;
    (void)type;
    if (!name || !name[0]) return NULL;
    slot = s_decl_bufs[s_decl_idx++ & 7];
    strncpy_s(slot, 128, name, _TRUNCATE);
    return slot;
}

static int c_actor_damage_ex(void *victim, void *decl, void *inflictor, void *attacker,
                             const float dir[3], const sh_script_damage_hit *hit)
{
    (void)victim; (void)inflictor; (void)attacker;
    g_dmg_calls++;
    g_dmg_last_amount = (hit && hit->has_amount) ? hit->amount : 0.0f;
    strncpy_s(g_dmg_last_decl, sizeof g_dmg_last_decl, decl ? (const char *)decl : "", _TRUNCATE);
    strncpy_s(g_dmg_last_gore, sizeof g_dmg_last_gore,
              (hit && hit->has_gore && hit->gore_decl) ? (const char *)hit->gore_decl : "", _TRUNCATE);
    if (dir) memcpy(g_dmg_last_dir, dir, 12);
    return 1;
}

static int w_weapon_state(void *e, sh_weapon_state_info *out)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !out) return 0;
    *out = f->weap_state;
    strncpy_s(out->weapon, sizeof out->weapon, f->weapon, _TRUNCATE);
    return 1;
}

static void fake_inv_add(fake_ent *f, const char *d)
{
    int i;
    if (!f || !d || !d[0]) return;
    for (i = 0; i < f->ninv_weapons; i++) {
        if (!_stricmp(f->inv_weapons[i], d)) return;
    }
    if (f->ninv_weapons < 8) {
        strncpy_s(f->inv_weapons[f->ninv_weapons++], 128, d, _TRUNCATE);
    }
}

static int w_remove_weapon(void *e, const char *decl_name, void *decl_ptr)
{
    fake_ent *f = (fake_ent *)e;
    int i, found = 0;
    (void)decl_ptr;
    if (!f) return 0;
    f->remove_calls++;
    strncpy_s(f->removed_weapon, sizeof f->removed_weapon, decl_name ? decl_name : "", _TRUNCATE);
    if (decl_name && decl_name[0]) {
        for (i = 0; i < f->ninv_weapons; i++) {
            if (!_stricmp(f->inv_weapons[i], decl_name)) {
                memmove(&f->inv_weapons[i], &f->inv_weapons[i + 1],
                        (size_t)(f->ninv_weapons - i - 1) * sizeof f->inv_weapons[0]);
                f->ninv_weapons--;
                found = 1;
                break;
            }
        }
    }
    return found || !f->ninv_weapons ? 1 : 0;
}

/* Weapon & idHands fake ops */
static int w_active(void *e, char *o, size_t c)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !f->weapon[0]) return 0;
    strncpy_s(o, c, f->weapon, _TRUNCATE);
    return 1;
}

static int w_give(void *e, const char *d)
{
    fake_ent *f = (fake_ent *)e;
    strncpy_s(f->given, sizeof f->given, d, _TRUNCATE);
    fake_inv_add(f, d);
    return 1;
}

static int w_has_weapon(void *e, const char *d)
{
    fake_ent *f = (fake_ent *)e;
    int i;
    if (!f || !d || !d[0]) return 0;
    for (i = 0; i < f->ninv_weapons; i++) {
        if (!_stricmp(f->inv_weapons[i], d)) return 1;
    }
    return 0;
}

static int w_weapons(void *e, char (*out)[256], int max_items)
{
    fake_ent *f = (fake_ent *)e;
    int i, n = 0;
    if (!f || !out || max_items <= 0) return 0;
    for (i = 0; i < f->ninv_weapons && n < max_items; i++) {
        strncpy_s(out[n++], 256, f->inv_weapons[i], _TRUNCATE);
    }
    return n;
}

static int w_set_ammo_for(void *e, const char *wep_decl, const char *ammo_name, int amount)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !wep_decl || !wep_decl[0] || amount < 0) return 0;
    if (f->fail_ammo_for) return 0;
    f->ammo_for_calls++;
    strncpy_s(f->last_ammo_for_wep, sizeof f->last_ammo_for_wep, wep_decl, _TRUNCATE);
    if (ammo_name && !_stricmp(ammo_name, "reserve")) f->last_ammo_for_reserve = amount;
    else f->last_ammo_for_clip = amount;
    return 1;
}

static int w_has_perk(void *e, const char *d)
{
    fake_ent *f = (fake_ent *)e;
    int i;
    if (!f || !d || !d[0]) return 0;
    for (i = 0; i < f->navail_perks; i++) {
        if (!_stricmp(f->avail_perks[i], d)) return 1;
    }
    return 0;
}

static int w_perk_active(void *e, const char *d)
{
    fake_ent *f = (fake_ent *)e;
    int i;
    if (!f || !d || !d[0]) return 0;
    for (i = 0; i < f->nactive_perks; i++) {
        if (!_stricmp(f->active_perks[i], d)) return 1;
    }
    return 0;
}

static int w_select(void *e, const char *d)
{
    fake_ent *f = (fake_ent *)e;
    strncpy_s(f->weapon, sizeof f->weapon, d, _TRUNCATE);
    return 1;
}

static int w_hands_play(void *e, const sh_hands_action_req *req)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !req) return 0;
    f->last_req_kind = req->kind;
    if (req->kind == SH_HANDS_REQ_PENDING_ACTION) {
        f->hands_pending_action = req->action_id;
        if (req->action_id == 6) f->hands_state_id = 1; /* reloading */
        else if (req->action_id == 39) f->hands_state_id = 10; /* charge_idle */
        else if (req->action_id == 11) f->hands_state_id = 18; /* transitioning */
        return 1;
    }
    if (req->kind == SH_HANDS_REQ_CUSTOM_ANIM) {
        f->hands_pending_action = 16; /* HANDSACTION_CUSTOM_ANIM */
        f->last_custom_anim = req->custom_anim;
        f->last_custom_wep_anim = req->custom_weapon_anim;
        return 1;
    }
    if (req->kind == SH_HANDS_REQ_ANIMWEB_STATE) {
        strncpy_s(f->hands_subweb, sizeof f->hands_subweb, req->subweb ? req->subweb : "", _TRUNCATE);
        strncpy_s(f->hands_node, sizeof f->hands_node, req->state ? req->state : "", _TRUNCATE);
        f->last_web_flags = req->flags;
        f->last_web_blend = req->blend_frames;
        return 1;
    }
    return 0;
}

static int w_hands_clear(void *e)
{
    fake_ent *f = (fake_ent *)e;
    if (!f) return 0;
    f->hands_pending_action = 0;
    f->hands_state_id = 0;
    f->hands_clear_calls++;
    return 1;
}

static int w_hands_state(void *e, sh_hands_state_info *out)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !out) return 0;
    out->state_id = f->hands_state_id;
    out->pending_action_id = f->hands_pending_action;
    strncpy_s(out->weapon, sizeof out->weapon, f->weapon, _TRUNCATE);
    strncpy_s(out->subweb, sizeof out->subweb, f->hands_subweb, _TRUNCATE);
    strncpy_s(out->node, sizeof out->node, f->hands_node, _TRUNCATE);
    return 1;
}

static int w_set_submesh(void *e, int slot, const char *mesh_name, int visible, int *out_prev)
{
    fake_ent *f = (fake_ent *)e;
    int i;
    if (!f || !mesh_name) return 0;
    for (i = 0; i < f->nmeshes; i++) {
        if (f->meshes[i].slot == slot && !_stricmp(f->meshes[i].name, mesh_name)) {
            if (out_prev) *out_prev = f->meshes[i].visible;
            f->meshes[i].visible = visible ? 1 : 0;
            return 1;
        }
    }
    return 0;
}

static int w_ammo(void *e, const char *ammo_name, sh_weapon_ammo_info *out)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !out) return 0;
    if (!ammo_name || !ammo_name[0] || !_stricmp(ammo_name, "active") || !_stricmp(ammo_name, "clip")) {
        out->count = f->clip_ammo;
        out->max_count = f->clip_max;
        out->reserve = f->reserve_ammo;
        out->separate_reserve = 1;
        return 1;
    }
    if (!_stricmp(ammo_name, "reserve")) {
        out->count = f->reserve_ammo;
        out->max_count = f->reserve_max;
        out->reserve = f->reserve_ammo;
        return 1;
    }
    if (!_stricmp(ammo_name, "ammo/sharedammopool/shells")) {
        out->count = f->shells_ammo;
        out->max_count = f->shells_max;
        out->reserve = f->shells_ammo;
        return 1;
    }
    return 0;
}

static int w_magazine(void *e, int *loaded, int *capacity, int *reserve)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || f->clip_max <= 0) return 0;
    *loaded = f->clip_ammo;
    *capacity = f->clip_max;
    *reserve = f->reserve_ammo;
    return 1;
}

static int w_set_ammo(void *e, const char *ammo_name, int amount)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || amount < 0) return 0;
    if (!ammo_name || !ammo_name[0] || !_stricmp(ammo_name, "active") || !_stricmp(ammo_name, "clip")) {
        f->clip_ammo = amount > f->clip_max ? f->clip_max : amount;
        return 1;
    }
    if (!_stricmp(ammo_name, "reserve")) {
        f->reserve_ammo = amount > f->reserve_max ? f->reserve_max : amount;
        return 1;
    }
    if (!_stricmp(ammo_name, "ammo/sharedammopool/shells")) {
        f->shells_ammo = amount > f->shells_max ? f->shells_max : amount;
        return 1;
    }
    return 0;
}

static int w_swap_variant(void *e, const char *decl_name, int instant, int give, int take_old)
{
    fake_ent *f = (fake_ent *)e;
    if (!f || !decl_name || !decl_name[0]) return 0;
    f->swap_count++;
    f->last_swap_instant = instant;
    f->last_swap_give = give;
    f->last_swap_take_old = take_old;
    if (give) {
        strncpy_s(f->given, sizeof f->given, decl_name, _TRUNCATE);
        fake_inv_add(f, decl_name);
    }
    if (f->defer_noninstant_swap && !instant) {
        /* Keep outgoing f->weapon active until the test flips it to simulate
         * asynchronous bringdown -> bringup. */
        return 1;
    }
    strncpy_s(f->weapon, sizeof f->weapon, decl_name, _TRUNCATE);
    /* Simulate engine resetting new weapon's clip to full unless caller restores it */
    f->clip_ammo = f->clip_max;
    return 1;
}

static int w_muzzle(void *e, int slot, float out_pos[3], float out_fwd[3])
{
    fake_ent *f = (fake_ent *)e;
    if (!f) return 0;
    memcpy(out_pos, f->muzzle_pos, 12);
    if (slot == SH_HANDS_SLOT_LEFT) out_pos[1] += 10.0f;
    memcpy(out_fwd, f->muzzle_fwd, 12);
    return 1;
}

static const char *g_src;
static const char *g_src_a;
static const char *g_src_b;
static int src_list(void *c, const char *s, sh_script_file_fn fn, void *fc) { (void)c; (void)s; fn(fc, "main.lua"); return 1; }
static int src_read(void *c, const char *s, const char *r, char **out, size_t *len)
{
    const char *body = g_src;
    (void)c;
    if (!r || strcmp(r, "main.lua")) return 0;
    if (s && g_src_a && strcmp(s, "hud_mod_a") == 0) body = g_src_a;
    else if (s && g_src_b && strcmp(s, "hud_mod_b") == 0) body = g_src_b;
    if (!body) return 0;
    *out = _strdup(body); *len = strlen(body);
    return 1;
}
static void src_rel(void *c, char *p) { (void)c; free(p); }

static void init_fake_world(void)
{
    memset(g_ents, 0, sizeof g_ents);
    g_game_ms = 1000;
    g_dmg_calls = 0;
    g_dmg_last_amount = 0.0f;
    g_dmg_last_decl[0] = 0;
    g_dmg_last_gore[0] = 0;

    /* Entity 0: player */
    g_fake_local_ply = &g_ents[0];
    g_ents[0].id = 1;
    g_ents[0].alive = 1;
    g_ents[0].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[0].cls = "idPlayer";
    g_ents[0].pos[0] = 0.0f; g_ents[0].pos[1] = 0.0f; g_ents[0].pos[2] = 0.0f;
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/heavy_cannon");
    g_ents[0].hands_state_id = 0;
    g_ents[0].hands_pending_action = 0;
    strcpy_s(g_ents[0].hands_subweb, sizeof g_ents[0].hands_subweb, "default");
    strcpy_s(g_ents[0].hands_node, sizeof g_ents[0].hands_node, "idle");
    g_ents[0].clip_ammo = 18;
    g_ents[0].clip_max = 30;
    g_ents[0].reserve_ammo = 90;
    g_ents[0].reserve_max = 180;
    g_ents[0].shells_ammo = 12;
    g_ents[0].shells_max = 24;
    g_ents[0].muzzle_pos[0] = 28.0f; g_ents[0].muzzle_pos[1] = -6.0f; g_ents[0].muzzle_pos[2] = 56.0f;
    g_ents[0].muzzle_fwd[0] = 1.0f;  g_ents[0].muzzle_fwd[1] = 0.0f;  g_ents[0].muzzle_fwd[2] = 0.0f;
    g_ents[0].weap_state.fire_mode = 1;
    g_ents[0].weap_state.shot_count = 17;
    g_ents[0].weap_state.zoomed = 1;
    g_ents[0].weap_state.zoom_fraction = 0.75f;
    g_ents[0].weap_state.heat = 0.45f;
    g_ents[0].weap_state.heat_glow = 0.30f;
    g_ents[0].weap_state.overheat_ms = 500;
    g_ents[0].weap_state.cooling_delay_ms = 250;
    g_ents[0].weap_state.charge = 0.8f;
    g_ents[0].weap_state.charge_state = 2;
    g_ents[0].weap_state.spin_degs = 120.5f;
    g_ents[0].weap_state.spin_dps = 720.0f;

    /* Named submeshes with known initial visibility for map_end restore verification */
    g_ents[0].nmeshes = 4;
    g_ents[0].meshes[0].slot = SH_HANDS_SLOT_RIGHT; strcpy_s(g_ents[0].meshes[0].name, 64, "mod_missiles"); g_ents[0].meshes[0].visible = 1;
    g_ents[0].meshes[1].slot = SH_HANDS_SLOT_RIGHT; strcpy_s(g_ents[0].meshes[1].name, 64, "mod_scope");    g_ents[0].meshes[1].visible = 0;
    g_ents[0].meshes[2].slot = SH_HANDS_SLOT_LEFT;  strcpy_s(g_ents[0].meshes[2].name, 64, "blade_left");   g_ents[0].meshes[2].visible = 1;
    g_ents[0].meshes[3].slot = SH_HANDS_SLOT_HANDS; strcpy_s(g_ents[0].meshes[3].name, 64, "sleeve_armor"); g_ents[0].meshes[3].visible = 1;

    fake_inv_add(&g_ents[0], "weapon/player/heavy_cannon");
    fake_inv_add(&g_ents[0], "weapon/player/pistol");
    strcpy_s(g_ents[0].avail_perks[0], 128, "perk/player/weapons/heavy_cannon/scope");
    strcpy_s(g_ents[0].avail_perks[1], 128, "perk/player/weapons/heavy_cannon/missiles");
    g_ents[0].navail_perks = 2;
    strcpy_s(g_ents[0].active_perks[0], 128, "perk/player/weapons/heavy_cannon/scope");
    g_ents[0].nactive_perks = 1;

    /* Entity 1: idAI2 (for wrong-kind typed-handle refusal & combat hitscan target) */
    g_ents[1].id = 2;
    g_ents[1].alive = 1;
    g_ents[1].kind = SH_SCRIPT_KIND_AI;
    g_ents[1].cls = "idAI2";
    g_ents[1].pos[0] = 200.0f; g_ents[1].pos[1] = 0.0f; g_ents[1].pos[2] = 0.0f;

    /* Entity 2: stock/vanilla idAI2 (not owned by any scripted mod) */
    g_ents[2].id = 3;
    g_ents[2].alive = 1;
    g_ents[2].kind = SH_SCRIPT_KIND_AI;
    g_ents[2].cls = "idAI2";
    g_ents[2].pos[0] = 320.0f; g_ents[2].pos[1] = 40.0f; g_ents[2].pos[2] = 10.0f;

    /* Entity 3: projectile entity */
    g_ents[3].id = 4;
    g_ents[3].alive = 1;
    g_ents[3].kind = SH_SCRIPT_KIND_OTHER;
    g_ents[3].cls = "idProjectile";
    g_ents[3].pos[0] = 150.0f; g_ents[3].pos[1] = 0.0f; g_ents[3].pos[2] = 48.0f;
}

/* Test 1: C API methods, argument checks, wrong-kind typed-handle refusal, and map_end reset */
static const char *k_c_api_script =
    "api = 1\n"
    "local function assert_wrong_kind(fn, name)\n"
    "    local ok, err = pcall(fn)\n"
    "    assert(not ok, name .. ' should refuse idAI2')\n"
    "    assert(tostring(err):find(name, 1, true), 'missing method name: ' .. tostring(err))\n"
    "    assert(tostring(err):find('is a player call; this is an idAI2', 1, true), 'wrong sentence: ' .. tostring(err))\n"
    "end\n"
    "on.spawn('ai/imp', function(e)\n"
    "    -- Every new weapon/hands method must refuse idAI2 with the typed-handle sentence\n"
    "    assert_wrong_kind(function() e:hands_play_action('reload') end, 'hands_play_action')\n"
    "    assert_wrong_kind(function() e:hands_state() end, 'hands_state')\n"
    "    assert_wrong_kind(function() e:weapon_set_submesh('mod_scope', true) end, 'weapon_set_submesh')\n"
    "    assert_wrong_kind(function() e:weapon_ammo() end, 'weapon_ammo')\n"
    "    assert_wrong_kind(function() e:set_weapon_ammo(10) end, 'set_weapon_ammo')\n"
    "    assert_wrong_kind(function() e:swap_weapon_variant(native('weapon/player/shotgun')) end, 'swap_weapon_variant')\n"
    "    assert_wrong_kind(function() e:weapon_muzzle_pos() end, 'weapon_muzzle_pos')\n"
    "    assert_wrong_kind(function() e:weapon_state() end, 'weapon_state')\n"
    "    assert_wrong_kind(function() e:has_weapon(native('weapon/player/pistol')) end, 'has_weapon')\n"
    "    assert_wrong_kind(function() e:weapons() end, 'weapons')\n"
    "    assert_wrong_kind(function() e:take_weapon(native('weapon/player/pistol')) end, 'take_weapon')\n"
    "    assert_wrong_kind(function() e:has_perk(native('perk/player/weapons/heavy_cannon/scope')) end, 'has_perk')\n"
    "    assert_wrong_kind(function() e:perk_active(native('perk/player/weapons/heavy_cannon/scope')) end, 'perk_active')\n"
    "end)\n"
    "on.map_start(function()\n"
    "    local ply = player.all()[1]\n"
    "    assert(ply ~= nil)\n"
    "    assert(weapon.set_first_person_weapon_tracers('weapon/player/custom', false))\n"
    "    assert(weapon.set_first_person_weapon_tracers('weapon/player/custom', false))\n"
    "    assert(weapon.set_first_person_weapon_tracers('weapon/player/other', false))\n"
    "    assert(weapon.set_weapon_spread_response('weapon/player/custom', 2.75, 240))\n"
    "    assert(weapon.set_weapon_spread_response('weapon/player/custom', 2.75, 240, 4, 11/190))\n"
    "    assert(not pcall(weapon.set_weapon_spread_response, 'weapon/player/custom', 2.75, 240, 4))\n"
    "    assert(not pcall(weapon.set_weapon_spread_response, 'weapon/player/custom', 2.75, 240, -1, 0))\n"
    "    assert(not pcall(weapon.set_weapon_spread_response, native('weapon/stock'), 2.75, 240))\n"
    "    assert(not pcall(weapon.set_weapon_spread_response, 'mods/foreign/weapon/x', 1, 240))\n"
    "    assert(not pcall(weapon.set_weapon_spread_response, 'weapon/player/custom', -1, 240))\n"
    "    assert(not pcall(weapon.set_weapon_spread_response, 'weapon/player/custom', 1, -1))\n"
    "    assert(weapon.set_first_person_weapon_tracers('weapon/player/other', true))\n"
    "    assert(not pcall(weapon.set_first_person_weapon_tracers, native('weapon/stock'), false))\n"
    "    assert(not pcall(weapon.set_first_person_weapon_tracers, 'mods/foreign/weapon/x', false))\n"
    "    assert(not pcall(weapon.set_first_person_weapon_tracers, 'weapon/x', 0))\n"
    "    -- 1. Initial hands_state\n"
    "    local st = ply:hands_state()\n"
    "    assert(st and st.state == 'idle' and st.state_id == 0)\n"
    "    assert(st.pending_action == 'none' and st.pending_action_id == 0)\n"
    "    assert(st.weapon == 'weapon/player/heavy_cannon')\n"
    "    assert(st.subweb == 'default' and st.node == 'idle')\n"
    "\n"
    "    -- 2. hands_play_action: named action, alias, raw int, custom_anim, animWeb path, clear\n"
    "    assert(ply:hands_play_action('reload') == true)\n"
    "    st = ply:hands_state()\n"
    "    assert(st.state == 'reloading' and st.pending_action == 'reload' and st.pending_action_id == 6)\n"
    "    assert(ply:hands_play_action('mod_swap') == true)\n"
    "    st = ply:hands_state()\n"
    "    assert(st.pending_action == 'bringup' and st.pending_action_id == 11)\n"
    "    assert(ply:hands_play_action(39) == true)\n"
    "    st = ply:hands_state()\n"
    "    assert(st.state == 'charge_idle' and st.pending_action == 'charge')\n"
    "    assert(ply:hands_play_action('custom_anim', { custom_anim = 4, custom_weapon_anim = 7 }) == true)\n"
    "    assert(ply:hands_play_action('mods/equip_scope', { flags = 2, blend_frames = 5 }) == true)\n"
    "    st = ply:hands_state()\n"
    "    assert(st.subweb == 'mods' and st.node == 'equip_scope')\n"
    "    -- Invalid action name raises cleanly\n"
    "    assert(not pcall(function() ply:hands_play_action('nonexistent_xyz') end))\n"
    "    -- Leave a dirty pending action so map_end reset can verify clearing it\n"
    "    assert(ply:hands_play_action('charge') == true)\n"
    "\n"
    "    -- 3. weapon_set_submesh across slots (including double-toggle so map_end must restore ORIGINAL)\n"
    "    assert(ply:weapon_set_submesh('mod_missiles', false) == true)\n"
    "    assert(ply:weapon_set_submesh('mod_missiles', true) == true)\n"
    "    assert(ply:weapon_set_submesh('mod_missiles', false) == true)\n"
    "    assert(ply:weapon_set_submesh('mod_scope', true) == true)\n"
    "    assert(ply:weapon_set_submesh('blade_left', false, 'left') == true)\n"
    "    assert(ply:weapon_set_submesh('sleeve_armor', false, 'hands') == true)\n"
    "    assert(ply:weapon_set_submesh('no_such_mesh', true) == false)\n"
    "    assert(not pcall(function() ply:weapon_set_submesh('mod_scope', 'yes') end))\n"
    "\n"
    "    -- 4. weapon_ammo & set_weapon_ammo\n"
    "    local cnt, mx, res = ply:weapon_ammo()\n"
    "    assert(cnt == 18 and mx == 30 and res == 90)\n"
    "    local mag, size, reserve = ply:weapon_magazine()\n"
    "    assert(mag == 18 and size == 30 and reserve == 90)\n"
    "    local rcnt, rmx = ply:weapon_ammo('reserve')\n"
    "    assert(rcnt == 90 and rmx == 180)\n"
    "    local scnt, smx = ply:weapon_ammo('ammo/sharedammopool/shells')\n"
    "    assert(scnt == 12 and smx == 24)\n"
    "    assert(ply:set_weapon_ammo(11) == true)\n"
    "    assert(ply:set_weapon_ammo(77, 'reserve') == true)\n"
    "    assert(ply:set_weapon_ammo(20, 'ammo/sharedammopool/shells') == true)\n"
    "    cnt, mx, res = ply:weapon_ammo()\n"
    "    assert(cnt == 11 and res == 77)\n"
    "    assert(not pcall(function() ply:set_weapon_ammo(-5) end))\n"
    "\n"
    "    -- 5. swap_weapon_variant with preserve_ammo=true, instant=true, take_old=true, submeshes & action\n"
    "    assert(ply:swap_weapon_variant(native('weapon/player/heavy_cannon_pb'), {\n"
    "        preserve_ammo = true,\n"
    "        instant = true,\n"
    "        take_old = true,\n"
    "        submeshes = { mod_scope = true, mod_missiles = false },\n"
    "        action = 'mod_swap',\n"
    "    }) == true)\n"
    "    assert(ply:active_weapon() == 'weapon/player/heavy_cannon_pb')\n"
    "    cnt, mx, res = ply:weapon_ammo()\n"
    "    assert(cnt == 11 and res == 77, 'preserve_ammo must keep clip=11 and reserve=77')\n"
    "\n"
    "    -- 6. weapon_muzzle_pos\n"
    "    local mp, mf = ply:weapon_muzzle_pos()\n"
    "    assert(mp and math.abs(mp.x - 28) < 0.01 and math.abs(mp.y + 6) < 0.01 and math.abs(mp.z - 56) < 0.01)\n"
    "    assert(mf and math.abs(mf.x - 1) < 0.01 and math.abs(mf.y) < 0.01)\n"
    "    local lmp = ply:weapon_muzzle_pos('left')\n"
    "    assert(lmp and math.abs(lmp.y - 4) < 0.01)\n"
    "\n"
    "    -- 7. weapon_state (G6) & select_weapon (G8-1)\n"
    "    local ws = ply:weapon_state()\n"
    "    assert(ws and ws.weapon == 'weapon/player/heavy_cannon_pb')\n"
    "    assert(ws.fire_mode == 1 and ws.mode == 'secondary' and ws.shot_count == 17)\n"
    "    assert(ws.zoomed == true and math.abs(ws.zoom_fraction - 0.75) < 0.001)\n"
    "    assert(math.abs(ws.heat - 0.45) < 0.001 and math.abs(ws.heat_glow - 0.30) < 0.001)\n"
    "    assert(ws.overheated == true and ws.overheat_ms == 500 and ws.cooling_delay_ms == 250)\n"
    "    assert(math.abs(ws.charge - 0.8) < 0.001 and ws.charge_state == 2 and ws.charging == true)\n"
    "    assert(math.abs(ws.spin_degs - 120.5) < 0.01 and math.abs(ws.spin_dps - 720.0) < 0.01)\n"
    "    assert(ply:select_weapon('weapon/custom_rifle') == true)\n"
    "    assert(ply:active_weapon() == 'mods/weap_c/weapon/custom_rifle')\n"
    "    assert(ply:select_weapon(native('weapon/player/heavy_cannon_pb')) == true)\n"
    "end)\n";

/* Test 2: require("weapon") Benchmark B multi-mod weapon + reticle + heat/charge + K3 combat */
static const char *k_lua_kit_script =
    "api = 1\n"
    "local weapon = require('weapon')\n"
    "local mod_changes = 0\n"
    "local alt_log = {}\n"
    "local overheated_count = 0\n"
    "local primary_shots = 0\n"
    "local ret_draws = 0\n"
    "\n"
    "local hc = weapon.register('weapon/player/heavy_cannon', {\n"
    "    mod_swap_button = 'RELOAD',\n"
    "    mod_swap_cooldown = 0.05,\n"
    "    hide_stock_reticle = true,\n"
    "    heat_per_shot = 0.4,\n"
    "    heat_decay = 0.2,\n"
    "    overheat_threshold = 1.0,\n"
    "    overheat_cooldown = 0.5,\n"
    "    charge_rate = 1.0,\n"
    "    on_overheat = function(ply, self)\n"
    "        overheated_count = overheated_count + 1\n"
    "    end,\n"
    "    on_mod_change = function(ply, new_mod, old_mod, self)\n"
    "        mod_changes = mod_changes + 1\n"
    "    end,\n"
    "    mods = {\n"
    "        {\n"
    "            name = 'micro_missiles',\n"
    "            decl = 'weapon/player/heavy_cannon',\n"
    "            submeshes = { mod_missiles = true, mod_scope = false },\n"
    "            hands_action = 'mod_swap',\n"
    "            archetype = 'rocket',\n"
    "            gore = 'rocket',\n"
    "            primary_fire = function(ply, name, info, self)\n"
    "                primary_shots = primary_shots + 1\n"
    "                return false\n"
    "            end,\n"
    "            alt_fire = function(ply, name, cmd, self)\n"
    "                alt_log[#alt_log + 1] = 'mm'\n"
    "            end,\n"
    "            reticle = { gap = 8, length = 10, arc_radius = 20, dot_radius = 2 },\n"
    "        },\n"
    "        {\n"
    "            name = 'precision_bolt',\n"
    "            decl = native('weapon/player/heavy_cannon_pb'),\n"
    "            submeshes = { mod_missiles = false, mod_scope = true },\n"
    "            hands_action = 'mod_swap',\n"
    "            archetype = 'gauss',\n"
    "            gore = 'gauss',\n"
    "            primary_fire = function(ply, name, info, self)\n"
    "                primary_shots = primary_shots + 1\n"
    "                local tr = self:hitscan(ply, { amount = 120, range = 2048 })\n"
    "                assert(tr and tr.landed == true)\n"
    "                return false\n"
    "            end,\n"
    "            alt_fire = function(ply, name, cmd, self)\n"
    "                alt_log[#alt_log + 1] = 'pb'\n"
    "            end,\n"
    "            reticle = function(h, ply, ctx, self)\n"
    "                ret_draws = ret_draws + 1\n"
    "                h.circle(h.width * 0.5, h.height * 0.5, 16, {color={1, 0.2, 0.2, 1},filled=false,thickness=2,segments=24})\n"
    "            end,\n"
    "        },\n"
    "    },\n"
    "})\n"
    "\n"
    "assert(hc:mod_name() == 'micro_missiles' and hc:mod_index() == 1)\n"
    "hc:set_charge(0.6)\n"
    "assert(math.abs(hc:charge() - 0.6) < 0.001)\n"
    "hc:update_meters(0.5, false)\n"
    "assert(hc:charge() < 0.6)\n"
    "\n"
    "on.hud_paint('check_state', function(h)\n"
    "    h.text(10, 10, string.format('mod=%s changes=%d shots=%d alts=%s oh=%d rd=%d',\n"
    "        tostring(hc:mod_name()), mod_changes, primary_shots,\n"
    "        table.concat(alt_log, ','), overheated_count, ret_draws), {color={1,1,1,1},scale=1,proportional=false})\n"
    "    if overheated_count > 0 then\n"
    "        hc:set_heat(0)\n"
    "    end\n"
    "end)\n";

static int find_hud_text(const char *substr)
{
    sh_hud_op ops[64];
    int i, n = sh_script_hud_copy_ops(ops, 64);
    for (i = 0; i < n; i++) {
        if (ops[i].kind == SH_HUD_OP_TEXT && strstr(ops[i].text, substr)) return 1;
    }
    return 0;
}

static void run_c_api_tests(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "weap_c", "Weapon C API Test" };
    sh_script_handle h_ply;

    init_fake_world();
    g_src = k_c_api_script;

    CHECK(sh_script_map_start(&mod, 1, src, 100, 0.0) == 1);
    CHECK(sh_script_handles_add_named(0, 2, "mods/weap_c/ai/imp", NULL) != 0);
    sh_script_tick(1.0, 0.016);

    if (sh_script_status("weap_c") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("weap_c");
        printf("FAIL weap_c stop line: %s\n", sl ? sl : "(none)");
        free(sl);
        g_fail = 1;
    }
    CHECK(sh_script_status("weap_c") == SH_SCRIPT_RUNNING);

    CHECK(sh_weapon_hides_tracers("mods/weap_c/weapon/player/custom"));
    CHECK(!sh_weapon_hides_tracers("mods/weap_c/weapon/player/other"));
    CHECK(sh_weapon_set_tracer_visibility("mods/weap_c2/weapon/player/custom", 0));
    sh_weapon_clear_tracer_visibility("weap_c2");
    CHECK(sh_weapon_hides_tracers("mods/weap_c/weapon/player/custom"));
    CHECK(!sh_weapon_hides_tracers("mods/weap_c2/weapon/player/custom"));

    /* Verify C state before map_end */
    CHECK(g_ents[0].last_custom_anim == 4 && g_ents[0].last_custom_wep_anim == 7);
    CHECK(g_ents[0].last_web_flags == 2 && g_ents[0].last_web_blend == 5);
    CHECK(g_ents[0].swap_count == 1 && g_ents[0].last_swap_instant == 1 && g_ents[0].last_swap_take_old == 1);
    CHECK(strcmp(g_ents[0].weapon, "weapon/player/heavy_cannon_pb") == 0);
    CHECK(g_ents[0].clip_ammo == 11 && g_ents[0].reserve_ammo == 77 && g_ents[0].shells_ammo == 20);
    /* Submeshes currently overridden */
    CHECK(g_ents[0].meshes[0].visible == 0); /* mod_missiles: originally 1 */
    CHECK(g_ents[0].meshes[1].visible == 1); /* mod_scope:    originally 0 */
    CHECK(g_ents[0].meshes[2].visible == 0); /* blade_left:   originally 1 */
    CHECK(g_ents[0].meshes[3].visible == 0); /* sleeve_armor: originally 1 */
    CHECK(g_ents[0].hands_pending_action != 0);
    CHECK(g_ents[0].hands_clear_calls == 0);

    h_ply = sh_script_handles_find(1, NULL);
    CHECK(h_ply != 0);

    /* Mandatory map_end teardown: must restore ALL submeshes to original visibility & clear hands action */
    sh_script_map_end();
    CHECK(!sh_weapon_hides_tracers("mods/weap_c/weapon/player/custom"));
    CHECK(g_ents[0].meshes[0].visible == 1); /* restored to 1 despite triple toggle */
    CHECK(g_ents[0].meshes[1].visible == 0); /* restored to 0 */
    CHECK(g_ents[0].meshes[2].visible == 1); /* restored to 1 */
    CHECK(g_ents[0].meshes[3].visible == 1); /* restored to 1 */
    CHECK(g_ents[0].hands_pending_action == 0);
    CHECK(g_ents[0].hands_clear_calls == 1);
}

static void run_held_state_test(const sh_script_source *src)
{
    sh_script_mod_desc mod = {"hand_hold", "Hands State Test"};
    init_fake_world();
    g_src = "api=1\non.map_start(function()\n"
            " local p=player.all()[1]; assert(p)\n"
            "  assert(not pcall(function() p:hands_play_action('web/loop',{interrupt_path=3}) end))\n"
            "  assert(not pcall(function() p:hands_play_action('web/loop',{return_to_idle=1}) end))\n"
            "  assert(p:hands_play_action('web/loop'))\n"
            "  assert(p:hands_play_action('web/loop',{return_to_idle=false,interrupt_path=2,interrupt_blend=1}))\n"
            " after(1.5,function() assert(p:hands_play_action('web/exit')) end)\nend)\n";
    CHECK(sh_script_map_start(&mod, 1, src, 100, 0) == 1);
    sh_script_tick(1, .016);
    for (int i = 0; i < 8; i++) sh_script_weapon_tick();
    CHECK(sh_script_status("hand_hold") == SH_SCRIPT_RUNNING);
    CHECK(!strcmp(g_ents[0].hands_node, "loop"));
    CHECK(g_ents[0].last_web_flags == 2 && g_ents[0].last_web_blend == 1);
    sh_script_tick(3, .016);
    for (int i = 0; i < 8; i++) sh_script_weapon_tick();
    CHECK(!strcmp(g_ents[0].hands_node, "idle"));
    sh_script_map_end();
}

static void run_lua_kit_tests(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "weap_kit", "Weapon Lua Kit Test" };
    sh_script_handle h_ply;
    uint32_t mh = 0, ms = 0, sph = 0, sps = 0;
    int fwd = 0, right = 0, up = 0, inh = 0;
    uint32_t btns = 0;

    init_fake_world();
    g_src = k_lua_kit_script;

    CHECK(sh_script_map_start(&mod, 1, src, 200, 0.0) == 1);
    CHECK(sh_script_handles_add_named(0, 2, "mods/weap_kit/ai/imp", NULL) != 0);

    /* Tick 1: heavy_cannon equipped -> custom reticle drawn + stock reticle hidden (bit 8) */
    sh_script_tick(1.0, 0.016);
    if (sh_script_status("weap_kit") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("weap_kit");
        printf("FAIL weap_kit stop line: %s\n", sl ? sl : "(none)");
        free(sl);
        g_fail = 1;
    }
    CHECK(sh_script_status("weap_kit") == SH_SCRIPT_RUNNING);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0x08u); /* RETICLE hidden while custom weapon equipped */
    CHECK(find_hud_text("mod=micro_missiles changes=0 shots=0"));

    /* Fire 3 primary shots in micro_missiles: 0.4 + 0.4 + 0.4 -> overheats on 3rd shot */
    h_ply = sh_script_handles_find(1, NULL);
    CHECK(h_ply != 0);
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/heavy_cannon") == 0);
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/heavy_cannon") == 0);
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/heavy_cannon") == 0);
    /* 4th shot blocked while overheated (primary_shots stays 3) */
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/heavy_cannon") == 0);

    /* Alt fire in micro_missiles */
    btns = sh_script_player_button_bit("ALTFIRE");
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);

    /* Tick 2 clears overheat via on.tick hook */
    sh_script_tick(2.0, 0.016);
    CHECK(find_hud_text("mod=micro_missiles changes=0 shots=3 alts=mm oh=1 rd=0"));

    /* Press RELOAD (mod_swap_button): swaps to precision_bolt, suppresses RELOAD bit,
     * calls swap_weapon_variant(heavy_cannon_pb), toggles submeshes & plays mod_swap action */
    btns = sh_script_player_button_bit("RELOAD");
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
    CHECK((btns & sh_script_player_button_bit("RELOAD")) == 0);
    CHECK(g_ents[0].last_swap_take_old == 1); /* M1: weapon.lua defaults take_old=true on multi-mod switch */
    CHECK(strcmp(g_ents[0].weapon, "weapon/player/heavy_cannon_pb") == 0);
    CHECK(g_ents[0].meshes[0].visible == 0); /* mod_missiles hidden */
    CHECK(g_ents[0].meshes[1].visible == 1); /* mod_scope shown */
    CHECK(g_ents[0].hands_pending_action == 11); /* HANDSACTION_BRINGUP ("mod_swap") */

    /* Holding RELOAD on next frame must NOT strobe back to micro_missiles (rising edge only) */
    btns = sh_script_player_button_bit("RELOAD");
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
    CHECK(strcmp(g_ents[0].weapon, "weapon/player/heavy_cannon_pb") == 0);

    /* Fire primary in precision_bolt -> executes handle:hitscan -> K3 combat.damage_hit with gauss archetype/gore */
    CHECK(sh_script_weapon_fire_check(h_ply, "weapon/player/heavy_cannon_pb") == 0);
    CHECK(g_dmg_calls == 1);
    CHECK(fabsf(g_dmg_last_amount - 120.0f) < 0.01f);
    CHECK(strstr(g_dmg_last_decl, "gauss") != NULL);
    CHECK(strstr(g_dmg_last_gore, "gauss") != NULL);
    CHECK(fabsf(g_dmg_last_dir[0] - 1.0f) < 0.01f);

    /* Alt fire in precision_bolt */
    btns = sh_script_player_button_bit("ALTFIRE");
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);

    /* Tick 3: precision_bolt variant still keeps stock reticle hidden and runs precision_bolt reticle fn */
    sh_script_tick(3.0, 0.016);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0x08u);
    CHECK(find_hud_text("mod=precision_bolt changes=1 shots=4 alts=mm,pb oh=1 rd=1"));

    /* Switch to a stock weapon -> stock reticle MUST automatically restore (bit 8 cleared) */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/shotgun");
    sh_script_tick(4.0, 0.016);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0u);

    /* Switch back to custom weapon -> stock reticle hides again */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/heavy_cannon_pb");
    sh_script_tick(5.0, 0.016);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0x08u);

    /* map_end restores submeshes, clears hands action, and resets stock HUD masks */
    sh_script_map_end();
    CHECK(g_ents[0].meshes[0].visible == 1);
    CHECK(g_ents[0].meshes[1].visible == 0);
    CHECK(g_ents[0].hands_pending_action == 0);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK(mh == 0u && ms == 0u);
}

/* Test 3: G8-2 InitForFire, G8-3 deferred take_old, G3 pressed/released edges,
 * G4 on.kill, G5 on.projectile_impact, and M1 hitscan + client-realm guard. */
static const char *k_seams_script =
    "api = 1\n"
    "local fire_log = {}\n"
    "local edge_log = {}\n"
    "local kill_log = {}\n"
    "local impact_log = {}\n"
    "\n"
    "on.weapon_fire('test_fire_modes', function(ply, name, info)\n"
    "    fire_log[#fire_log + 1] = string.format('%s:%s:%d', name, tostring(info.mode), tonumber(info.fire_mode) or -1)\n"
    "    if info.mode == 'secondary' then return false end\n"
    "end)\n"
    "\n"
    "on.before_player_input('test_edges', function(ply, cmd)\n"
    "    local p_rel = cmd:pressed('RELOAD') and 1 or 0\n"
    "    local r_rel = cmd:released('RELOAD') and 1 or 0\n"
    "    local h_rel = cmd:held('RELOAD') and 1 or 0\n"
    "    local p_alt = cmd:pressed('ALTFIRE') and 1 or 0\n"
    "    local r_alt = cmd:released('ALTFIRE') and 1 or 0\n"
    "    edge_log[#edge_log + 1] = string.format('h=%d,pr=%d,rr=%d,pa=%d,ra=%d,pb=%d,rb=%d',\n"
    "        h_rel, p_rel, r_rel, p_alt, r_alt, cmd.pressed_buttons, cmd.released_buttons)\n"
    "    if cmd:pressed('RELOAD') then cmd:clear_button('RELOAD') end\n"
    "end)\n"
    "\n"
    "on.kill('test_universal_kill', function(victim, info)\n"
    "    assert(victim ~= nil)\n"
    "    local has_att = info.attacker ~= nil and 1 or 0\n"
    "    local has_inf = info.inflictor ~= nil and 1 or 0\n"
    "    local px = info.pos and math.floor(info.pos.x + 0.5) or -1\n"
    "    kill_log[#kill_log + 1] = string.format('att=%d,inf=%d,dmg=%s,dt=%d,px=%d',\n"
    "        has_att, has_inf, tostring(info.damage), tonumber(info.damage_types) or -1, px)\n"
    "end)\n"
    "\n"
    "on.projectile_impact('test_proj_impact', function(proj, info)\n"
    "    assert(proj ~= nil)\n"
    "    local has_own = info.owner ~= nil and 1 or 0\n"
    "    local has_vic = info.victim ~= nil and 1 or 0\n"
    "    local px = info.point and math.floor(info.point.x + 0.5) or -1\n"
    "    local nz = info.normal and math.floor(info.normal.z + 0.5) or -1\n"
    "    impact_log[#impact_log + 1] = string.format('d=%s,own=%d,vic=%d,px=%d,nz=%d,b=%d,st=%d,mf=%d',\n"
    "        tostring(info.decl), has_own, has_vic, px, nz,\n"
    "        tonumber(info.body_id) or -1, tonumber(info.surface_type) or -1, tonumber(info.model_feature) or -1)\n"
    "end)\n"
    "\n"
    "on.hud_paint('dump_seams', function(h)\n"
    "    h.text(10, 10, 'FIRE=' .. table.concat(fire_log, '|'), {color={1,1,1,1},scale=1,proportional=false})\n"
    "    h.text(10, 30, 'EDGE=' .. table.concat(edge_log, '|'), {color={1,1,1,1},scale=1,proportional=false})\n"
    "    h.text(10, 50, 'KILL=' .. table.concat(kill_log, '|'), {color={1,1,1,1},scale=1,proportional=false})\n"
    "    h.text(10, 70, 'IMP=' .. table.concat(impact_log, '|'), {color={1,1,1,1},scale=1,proportional=false})\n"
    "end)\n";

static const char *k_client_realm_weapon_script =
    "api = 1\n"
    "local weapon = require('weapon')\n"
    "local w = weapon.register('weapon/player/heavy_cannon', {\n"
    "    on_deploy = function() end,\n"
    "    on_holster = function() end,\n"
    "    primary_fire = function() return false end,\n"
    "    alt_fire = function() end,\n"
    "    reticle = { gap = 6, length = 10 },\n"
    "})\n"
    "w:unregister()\n";

static void run_seams_tests(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "weap_seams", "Weapon Seams Test" };
    sh_script_handle h_ply, h_mod_ai, h_vanilla_ai, h_proj;
    uint8_t raw_wep[0x1800];
    uint8_t raw_fp[0x200];
    uint8_t raw_trace[0x80];
    sh_proj_collision_info col;
    int fwd = 0, right = 0, up = 0, inh = 0;
    uint32_t btns = 0;
    uint32_t rel_bit = sh_script_player_button_bit("RELOAD");
    uint32_t alt_bit = sh_script_player_button_bit("ALTFIRE");
    float pos1[3] = { 200.0f, 0.0f, 0.0f };
    float pos2[3] = { 320.0f, 40.0f, 10.0f };
    float pt[3] = { 180.0f, 12.0f, 52.0f };
    float nrm[3] = { 0.0f, 0.0f, 1.0f };
    int32_t i32;
    uint32_t u32;

    /* Pure offset helpers for InitForFire hologram guard & fire_mode */
    memset(raw_fp, 0, sizeof raw_fp);
    CHECK(sh_script_weapon_is_hologram_fp(NULL) == 0);
    CHECK(sh_script_weapon_is_hologram_fp(raw_fp) == 0);
    raw_fp[SH_FIREPARMS_HOLOGRAM_OFF] = 0x02u; /* bit 0 still clear */
    CHECK(sh_script_weapon_is_hologram_fp(raw_fp) == 0);
    raw_fp[SH_FIREPARMS_HOLOGRAM_OFF] = 0x01u; /* bit 0 set -> hologram */
    CHECK(sh_script_weapon_is_hologram_fp(raw_fp) == 1);

    memset(raw_wep, 0, sizeof raw_wep);
    *(int *)(raw_wep + SH_WEAPON_INIT_FIRE_MODE_OFF) = 1;
    *(int *)(raw_wep + SH_WEAPON_FIRE_MODE_OFF) = 0;
    CHECK(sh_script_weapon_fire_mode_of(raw_wep) == 1);
    *(int *)(raw_wep + SH_WEAPON_INIT_FIRE_MODE_OFF) = -1;
    *(int *)(raw_wep + SH_WEAPON_FIRE_MODE_OFF) = 1;
    CHECK(sh_script_weapon_fire_mode_of(raw_wep) == 1);
    *(int *)(raw_wep + SH_WEAPON_FIRE_MODE_OFF) = 0;
    CHECK(sh_script_weapon_fire_mode_of(raw_wep) == 0);

    init_fake_world();
    sh_script_combat_reset();
    g_src = k_seams_script;

    CHECK(sh_script_map_start(&mod, 1, src, 300, 0.0) == 1);
    h_ply        = sh_script_handles_ref(1);
    h_mod_ai     = sh_script_handles_add_named(0, 2, "mods/weap_seams/ai/imp", NULL);
    h_vanilla_ai = sh_script_handles_ref(3);
    h_proj       = sh_script_handles_ref(4);
    CHECK(h_ply != 0 && h_mod_ai != 0 && h_vanilla_ai != 0 && h_proj != 0);

    /* G8-2: primary allows (returns 1), secondary suppresses (returns 0), hologram skips Lua (returns 1) */
    CHECK(sh_script_weapon_fire_check_ex(h_ply, "weapon/player/test_rifle", 0, 0) == 1);
    CHECK(sh_script_weapon_fire_check_ex(h_ply, "weapon/player/test_rifle", 1, 0) == 0);
    CHECK(sh_script_weapon_fire_check_ex(h_ply, "weapon/player/test_rifle", 1, 1) == 1); /* hologram skipped! */

    /* G3: Frame 1 press RELOAD (handler clears RELOAD); Frame 2 hold RELOAD; Frame 3 release RELOAD + press ALTFIRE */
    btns = rel_bit;
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
    CHECK((btns & rel_bit) == 0); /* cleared by handler */
    btns = rel_bit;
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);
    CHECK((btns & rel_bit) == rel_bit); /* NOT pressed on frame 2, so handler did not clear it */
    btns = alt_bit;
    sh_script_player_dispatch_ucmd(h_ply, &fwd, &right, &up, &btns, &inh);

    /* G4: on.kill fires once for modded demon AND once for vanilla demon; duplicate suppressed */
    {
        sh_script_event ev = { 0 };
        ev.kind = SH_SCRIPT_EV_KILL;
        ev.self = h_mod_ai;
        ev.other = h_ply;
        ev.third = h_proj;
        ev.text = "mods/weap_seams/dmg/blast";
        ev.extra[0] = 4096;
        ev.flags = SH_SCRIPT_EVF_VEC;
        memcpy(ev.vec, pos1, sizeof pos1);
        CHECK(sh_script_combat_first_death(ev.self));
        CHECK(sh_script_hook_post(SH_SCRIPT_HOOK_KILL, &ev));
        CHECK(!sh_script_combat_first_death(ev.self));
        ev.self = h_vanilla_ai;
        ev.third = 0;
        ev.text = "damage/player/base";
        ev.extra[0] = 16;
        memcpy(ev.vec, pos2, sizeof pos2);
        CHECK(sh_script_combat_first_death(ev.self));
        CHECK(sh_script_hook_post(SH_SCRIPT_HOOK_KILL, &ev));
        CHECK(!sh_script_combat_first_death(ev.self));
    }

    /* G5: parse raw trace_t, verify sky/noimpact bit 1 skip, then entity hit and world hit */
    memset(raw_trace, 0, sizeof raw_trace);
    memcpy(raw_trace + SH_COMBAT_TRACE_POINT,  pt,  sizeof pt);
    memcpy(raw_trace + SH_COMBAT_TRACE_NORMAL, nrm, sizeof nrm);
    i32 = 1; /* sky/noimpact bit 0 set */
    memcpy(raw_trace + SH_COMBAT_TRACE_SURF_FLAGS, &i32, 4);
    i32 = 7; memcpy(raw_trace + SH_COMBAT_TRACE_SURF_TYPE,  &i32, 4);
    i32 = 3; memcpy(raw_trace + SH_COMBAT_TRACE_MODEL_FEAT, &i32, 4);
    u32 = 2; memcpy(raw_trace + SH_COMBAT_TRACE_VICTIM_SID, &u32, 4);
    i32 = 5; memcpy(raw_trace + SH_COMBAT_TRACE_BODY_ID,    &i32, 4);
    CHECK(sh_script_combat_parse_collision(raw_trace, &col) == 1);
    CHECK(col.skip_noimpact == 1);
    CHECK(sh_script_combat_post_proj_impact(h_proj, "mods/weap_seams/proj/orb", h_ply, h_mod_ai, &col) == 0);

    /* Clear sky/noimpact flag -> fires with victim */
    i32 = 0;
    memcpy(raw_trace + SH_COMBAT_TRACE_SURF_FLAGS, &i32, 4);
    CHECK(sh_script_combat_parse_collision(raw_trace, &col) == 1);
    CHECK(col.skip_noimpact == 0 && col.body_id == 5 && col.surface_type == 7 && col.model_feature == 3);
    CHECK(col.victim_spawn_id == 2 && fabsf(col.point[0] - 180.0f) < 0.01f && fabsf(col.normal[2] - 1.0f) < 0.01f);
    CHECK(sh_script_combat_post_proj_impact(h_proj, "mods/weap_seams/proj/orb", h_ply, h_mod_ai, &col) == 1);
    /* World hit (victim == 0) */
    CHECK(sh_script_combat_post_proj_impact(h_proj, "mods/weap_seams/proj/orb", h_ply, 0, &col) == 1);

    /* G8-3: Deferred take_old waits until active weapon switches away from old weapon */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/old_variant");
    CHECK(sh_script_weapon_queue_take(1, NULL, NULL, "weapon/player/old_variant") == 1);
    CHECK(sh_script_weapon_pending_takes() == 1);

    /* Tick 1 drains queues, runs HUD dump, and ticks pending takes while old_variant is STILL active */
    sh_script_tick(1.0, 0.016);
    if (sh_script_status("weap_seams") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("weap_seams");
        printf("FAIL weap_seams stop line: %s\n", sl ? sl : "(none)");
        free(sl);
        g_fail = 1;
    }
    CHECK(sh_script_status("weap_seams") == SH_SCRIPT_RUNNING);
    CHECK(g_ents[0].remove_calls == 0);
    CHECK(sh_script_weapon_pending_takes() == 1);

    CHECK(find_hud_text("FIRE=weapon/player/test_rifle:primary:0|weapon/player/test_rifle:secondary:1"));
    CHECK(find_hud_text("EDGE=h=1,pr=1,rr=0,pa=0,ra=0,pb=128,rb=0|h=1,pr=0,rr=0,pa=0,ra=0,pb=0,rb=0|h=0,pr=0,rr=1,pa=1,ra=0,pb=4,rb=128"));
    CHECK(find_hud_text("KILL=att=1,inf=1,dmg=mods/weap_seams/dmg/blast,dt=4096,px=200|att=1,inf=0,dmg=damage/player/base,dt=16,px=320"));
    CHECK(find_hud_text("IMP=d=mods/weap_seams/proj/orb,own=1,vic=1,px=180,nz=1,b=5,st=7,mf=3|d=mods/weap_seams/proj/orb,own=1,vic=0,px=180,nz=1,b=5,st=7,mf=3"));

    /* Now switch active weapon away from old_variant -> Tick 2 must flush deferred remove_weapon */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/new_variant");
    sh_script_tick(2.0, 0.016);
    CHECK(g_ents[0].remove_calls == 1);
    CHECK(strcmp(g_ents[0].removed_weapon, "weapon/player/old_variant") == 0);
    CHECK(sh_script_weapon_pending_takes() == 0);

    /* Cancel take on swap-back: must NOT remove when cancelled */
    CHECK(sh_script_weapon_queue_take(1, NULL, NULL, "weapon/player/new_variant") == 1);
    sh_script_weapon_cancel_take(1, NULL, NULL, "weapon/player/new_variant");
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/other_variant");
    sh_script_tick(3.0, 0.016);
    CHECK(g_ents[0].remove_calls == 1);

    /* Queue another take and verify map_end clears pending takes without firing remove_weapon */
    CHECK(sh_script_weapon_queue_take(1, NULL, NULL, "weapon/player/other_variant") == 1);
    CHECK(sh_script_weapon_pending_takes() == 1);
    sh_script_map_end();
    CHECK(sh_script_weapon_pending_takes() == 0);
    CHECK(g_ents[0].remove_calls == 1);

    /* M1: Client realm guard in weapon.lua must not raise on server-only hooks */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_src = k_client_realm_weapon_script;
    {
        sh_script_mod_desc cmod = { "weap_cli", "Weapon Client Realm Test" };
        CHECK(sh_script_map_start(&cmod, 1, src, 400, 0.0) == 1);
        sh_script_tick(1.0, 0.016);
        if (sh_script_status("weap_cli") != SH_SCRIPT_RUNNING) {
            char *sl = sh_script_stop_line_dup("weap_cli");
            printf("FAIL weap_cli stop line: %s\n", sl ? sl : "(none)");
            free(sl);
            g_fail = 1;
        }
        CHECK(sh_script_status("weap_cli") == SH_SCRIPT_RUNNING);
        sh_script_map_end();
    }
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static const char *k_inv_perk_swap_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    local ply = player.all()[1]\n"
    "    assert(ply ~= nil)\n"
    "    -- Inventory queries & take_weapon\n"
    "    assert(ply:has_weapon(native('weapon/player/heavy_cannon')) == true)\n"
    "    assert(ply:has_weapon(native('weapon/player/pistol')) == true)\n"
    "    assert(ply:has_weapon(native('weapon/player/bfg')) == false)\n"
    "    local list = ply:weapons()\n"
    "    assert(type(list) == 'table' and #list == 2)\n"
    "    assert(list[1] == 'weapon/player/heavy_cannon' and list[2] == 'weapon/player/pistol')\n"
    "    assert(ply:take_weapon(native('weapon/player/pistol')) == true)\n"
    "    assert(ply:has_weapon(native('weapon/player/pistol')) == false)\n"
    "    list = ply:weapons()\n"
    "    assert(#list == 1 and list[1] == 'weapon/player/heavy_cannon')\n"
    "\n"
    "    -- Perk queries\n"
    "    assert(ply:has_perk(native('perk/player/weapons/heavy_cannon/scope')) == true)\n"
    "    assert(ply:has_perk(native('perk/player/weapons/heavy_cannon/missiles')) == true)\n"
    "    assert(ply:has_perk(native('perk/player/weapons/shotgun/burst')) == false)\n"
    "    assert(ply:perk_active(native('perk/player/weapons/heavy_cannon/scope')) == true)\n"
    "    assert(ply:perk_active(native('perk/player/weapons/heavy_cannon/missiles')) == false)\n"
    "\n"
    "    -- Non-instant variant swap: must write ammo to target & defer submesh/action\n"
    "    assert(ply:swap_weapon_variant(native('weapon/player/heavy_cannon_b'), {\n"
    "        instant = false,\n"
    "        preserve_ammo = true,\n"
    "        take_old = false,\n"
    "        submeshes = { mod_scope = true, mod_missiles = false },\n"
    "        action = 'mod_swap',\n"
    "    }) == true)\n"
    "end)\n";

static const char *k_hud_owner_a_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    ui.hide_widget('reticle', true)\n"
    "    after(1.5, function()\n"
    "        ui.hide_widget('reticle', false)\n"
    "    end)\n"
    "end)\n";

static const char *k_hud_owner_b_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    ui.hide_widget('reticle', true)\n"
    "    after(2.5, function()\n"
    "        error('simulated mod b crash')\n"
    "    end)\n"
    "end)\n";

static void run_inventory_perk_swap_hud_tests(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "weap_inv_perk", "Weapon Inv Perk Test" };
    sh_script_mod_desc hud_mods[2] = {
        { "hud_mod_a", "HUD Owner A" },
        { "hud_mod_b", "HUD Owner B" }
    };
    uint32_t hide = 0, show = 0, sp_hide = 0, sp_show = 0;

    /* 1. Inventory, perks, and deferred non-instant variant swap */
    init_fake_world();
    g_ents[0].defer_noninstant_swap = 1;
    g_src = k_inv_perk_swap_script;
    g_src_a = NULL;
    g_src_b = NULL;

    CHECK(sh_script_map_start(&mod, 1, src, 500, 0.0) == 1);
    if (sh_script_status("weap_inv_perk") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("weap_inv_perk");
        printf("FAIL weap_inv_perk stop line: %s\n", sl ? sl : "(none)");
        free(sl);
        g_fail = 1;
    }
    CHECK(sh_script_status("weap_inv_perk") == SH_SCRIPT_RUNNING);
    /* Clip + reserve ammo were applied directly to the target weapon via set_weapon_ammo_for */
    CHECK(g_ents[0].ammo_for_calls == 2);
    CHECK(strcmp(g_ents[0].last_ammo_for_wep, "weapon/player/heavy_cannon_b") == 0);
    CHECK(g_ents[0].last_ammo_for_clip == 18);
    CHECK(g_ents[0].last_ammo_for_reserve == 90);
    /* Outgoing weapon is STILL active -> submeshes & hands action MUST NOT be mutated yet */
    CHECK(strcmp(g_ents[0].weapon, "weapon/player/heavy_cannon") == 0);
    CHECK(g_ents[0].meshes[0].visible == 1); /* mod_missiles still visible */
    CHECK(g_ents[0].meshes[1].visible == 0); /* mod_scope still hidden */
    CHECK(g_ents[0].hands_pending_action == 0);
    CHECK(sh_script_weapon_pending_swaps() == 1);

    /* Tick 1 while outgoing weapon is still active: still deferred */
    sh_script_tick(1.0, 0.016);
    CHECK(g_ents[0].meshes[0].visible == 1);
    CHECK(g_ents[0].meshes[1].visible == 0);
    CHECK(g_ents[0].hands_pending_action == 0);
    CHECK(sh_script_weapon_pending_swaps() == 1);

    /* Now engine completes bringup to heavy_cannon_b -> Tick 2 applies submeshes & action */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/heavy_cannon_b");
    sh_script_tick(2.0, 0.016);
    CHECK(sh_script_weapon_pending_swaps() == 0);
    CHECK(g_ents[0].meshes[0].visible == 0); /* mod_missiles hidden */
    CHECK(g_ents[0].meshes[1].visible == 1); /* mod_scope shown */
    CHECK(g_ents[0].hands_pending_action == 11); /* bringup / mod_swap */

    /* Map end restores tracked submeshes and clears state */
    sh_script_map_end();
    CHECK(g_ents[0].meshes[0].visible == 1);
    CHECK(g_ents[0].meshes[1].visible == 0);
    CHECK(sh_script_weapon_pending_swaps() == 0);

    /* 2. Multi-mod ui.hide_widget('reticle', ...) isolation & crash teardown */
    init_fake_world();
    g_src = NULL;
    g_src_a = k_hud_owner_a_script;
    g_src_b = k_hud_owner_b_script;

    CHECK(sh_script_map_start(hud_mods, 2, src, 600, 0.0) == 2);
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    CHECK((hide & 0x8u) == 0x8u);

    /* t = 1.0: both mods still hide reticle */
    sh_script_tick(1.0, 0.016);
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    CHECK((hide & 0x8u) == 0x8u);

    /* t = 2.0: mod A unhides reticle, but mod B still hides it -> MUST remain hidden */
    sh_script_tick(2.0, 0.016);
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    CHECK((hide & 0x8u) == 0x8u);

    /* t = 3.0: mod B errors and closes -> its hidden bits MUST clear automatically */
    sh_script_tick(3.0, 0.016);
    CHECK(sh_script_status("hud_mod_a") == SH_SCRIPT_RUNNING);
    CHECK(sh_script_status("hud_mod_b") == SH_SCRIPT_STOPPED);
    sh_script_hud_stock_masks(&hide, &show, &sp_hide, &sp_show);
    CHECK((hide & 0x8u) == 0u);

    sh_script_map_end();
    g_src_a = NULL;
    g_src_b = NULL;
}

static int f_event(void *e, const char *name, const sh_script_earg *args, int nargs, sh_script_earg *ret, int post)
{
    fake_ent *f = (fake_ent *)e;
    (void)args; (void)nargs; (void)post;
    if (!f || !name || !ret || !f->report_hp) return 0;
    if (!strcmp(name, "getPlayerHealth")) {
        ret->type = 'f';
        ret->f = f->hp;
        return 1;
    }
    if (!strcmp(name, "getPlayerMaxHealth")) {
        ret->type = 'f';
        ret->f = 100.0f;
        return 1;
    }
    return 0;
}

static const char *k_zero_ammo_swap_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    local ply = player.all()[1]\n"
    "    assert(ply ~= nil)\n"
    "    assert(ply:set_weapon_ammo(0) == true)\n"
    "    assert(ply:set_weapon_ammo(0, 'reserve') == true)\n"
    "    -- 1. Instant swap with 0 ammo must preserve 0 (not refill to max)\n"
    "    assert(ply:swap_weapon_variant(native('weapon/player/heavy_cannon_pb'), {\n"
    "        preserve_ammo = true, instant = true\n"
    "    }) == true)\n"
    "    local cnt, mx, res = ply:weapon_ammo()\n"
    "    assert(cnt == 0 and res == 0, 'zero ammo instant swap leaked: ' .. tostring(cnt))\n"
    "    -- 2. Deferred swap where set_weapon_ammo_for fails must defer and still write 0 on equip\n"
    "    assert(ply:swap_weapon_variant(native('weapon/player/heavy_cannon_mm'), {\n"
    "        preserve_ammo = true, instant = false\n"
    "    }) == true)\n"
    "end)\n";

static const char *k_dead_swap_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    local ply = player.all()[1]\n"
    "    assert(ply ~= nil)\n"
    "    assert(ply:swap_weapon_variant(native('weapon/player/heavy_cannon_pb'), {\n"
    "        preserve_ammo = true, instant = true\n"
    "    }) == false, 'dead player must not swap weapon variants')\n"
    "end)\n";

static void run_zero_ammo_and_dead_swap_tests(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "weap_edge", "Weapon Edge Test" };

    /* 1. Zero-ammo instant + deferred fallback swap (defers even when set_weapon_ammo_for works) */
    init_fake_world();
    g_ents[0].defer_noninstant_swap = 1;
    g_src = k_zero_ammo_swap_script;
    CHECK(sh_script_map_start(&mod, 1, src, 700, 0.0) == 1);
    sh_script_tick(1.0, 0.016);
    CHECK(sh_script_status("weap_edge") == SH_SCRIPT_RUNNING);
    CHECK(g_ents[0].clip_ammo == 0);
    CHECK(g_ents[0].ammo_for_calls == 0);
    CHECK(sh_script_weapon_pending_swaps() == 1);

    /* Simulate engine completing bringup with a full clip (30) -> tick must restore 0 */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/heavy_cannon_mm");
    g_ents[0].clip_ammo = g_ents[0].clip_max;
    g_ents[0].reserve_ammo = g_ents[0].reserve_max;
    sh_script_tick(1.1, 0.016);
    CHECK(sh_script_weapon_pending_swaps() == 0);
    CHECK(g_ents[0].clip_ammo == 0 && g_ents[0].reserve_ammo == 0);
    sh_script_map_end();

    /* 2. Dead player swap guard */
    init_fake_world();
    g_ents[0].report_hp = 1;
    g_ents[0].hp = 0.0f;
    g_src = k_dead_swap_script;
    CHECK(sh_script_map_start(&mod, 1, src, 710, 0.0) == 1);
    sh_script_tick(1.0, 0.016);
    CHECK(sh_script_status("weap_edge") == SH_SCRIPT_RUNNING);
    CHECK(g_ents[0].swap_count == 0);
    sh_script_map_end();

    /* Neither a realm change nor death during bringup may restore old
     * counts or remove the previous item on a later tick. */
    for (int client = 0; client <= 1; ++client) {
        init_fake_world();
        g_ents[0].defer_noninstant_swap = 1;
        g_src = k_zero_ammo_swap_script;
        CHECK(sh_script_map_start(&mod, 1, src, 720 + client, 0.0) == 1);
        sh_script_tick(1.0, 0.016);
        CHECK(sh_script_weapon_pending_swaps() == 1);
        CHECK(sh_script_weapon_queue_take(1, NULL, NULL, "old_variant"));
        strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/heavy_cannon_mm");
        g_ents[0].clip_ammo = 7;
        g_ents[0].reserve_ammo = 9;
        if (client) {
            sh_script_set_realm(SH_API_REALM_CLIENT);
            CHECK(!sh_script_weapon_queue_take(1, NULL, NULL, "other_variant"));
        } else {
            g_ents[0].report_hp = 1;
            g_ents[0].hp = 0;
        }
        sh_script_weapon_tick();
        CHECK(!sh_script_weapon_pending_swaps() && !sh_script_weapon_pending_takes());
        CHECK(g_ents[0].clip_ammo == 7 && g_ents[0].reserve_ammo == 9 && !g_ents[0].remove_calls);
        sh_script_set_realm(SH_API_REALM_SERVER);
        sh_script_map_end();
    }
}

static const char *k_give_opts_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    local ply = player.all()[1]\n"
    "    assert(ply:give_weapon(native('weapon/player/shotgun'), { play_intro = true, ammo = 14 }) == true)\n"
    "    assert(ply:active_weapon() == 'weapon/player/shotgun')\n"
    "    assert(not pcall(function() ply:give_weapon(native('weapon/player/shotgun'), 'bad') end))\n"
    "    assert(not pcall(function() ply:give_weapon(native('weapon/player/shotgun'), { play_intro = 'yes' }) end))\n"
    "    assert(not pcall(function() ply:give_weapon(native('weapon/player/shotgun'), { ammo = -1 }) end))\n"
    "end)\n";

static void run_intro_override_and_give_opts_tests(const sh_script_source *src)
{
    int mode = -1;
    void *ply_a = (void *)0x1111;
    void *ply_b = (void *)0x2222;
    void *decl_a = (void *)0xAAAA;
    void *decl_b = (void *)0xBBBB;

    /* Pure arm / match / consume / wildcard / cancel tests */
    sh_script_weapon_clear_intro_overrides();
    CHECK(sh_script_weapon_intro_override_count() == 0);
    sh_script_weapon_arm_intro(ply_a, decl_a, "weapon/player/shotgun", SH_INTRO_FORCE_ON);
    CHECK(sh_script_weapon_intro_override_count() == 1);
    CHECK(!sh_script_weapon_consume_intro(ply_b, decl_a, "weapon/player/shotgun", &mode));
    CHECK(!sh_script_weapon_consume_intro(ply_a, decl_b, "weapon/player/pistol", &mode));
    CHECK(sh_script_weapon_consume_intro(ply_a, decl_a, "weapon/player/shotgun", &mode));
    CHECK(mode == SH_INTRO_FORCE_ON);
    CHECK(sh_script_weapon_intro_override_count() == 0);

    /* Wildcard player (e.g. Give Weapon with non-player activator) */
    sh_script_weapon_arm_intro(NULL, decl_a, "weapon/player/shotgun", SH_INTRO_FORCE_OFF);
    CHECK(sh_script_weapon_consume_intro(ply_b, NULL, "mods/abc/weapon/player/shotgun", &mode));
    CHECK(mode == SH_INTRO_FORCE_OFF);
    CHECK(sh_script_weapon_intro_override_count() == 0);

    /* Cancel clears pending override */
    sh_script_weapon_arm_intro(ply_a, decl_a, "weapon/player/shotgun", SH_INTRO_FORCE_ON);
    sh_script_weapon_cancel_intro(ply_a, decl_a, "weapon/player/shotgun");
    CHECK(sh_script_weapon_intro_override_count() == 0);

    /* Multi-call query lifecycle: FORCE_ON stays active across repeated ShouldPlayIntroBringup
     * queries until played_intro latches to 1 (or weapon pointer changes). */
    {
        void *wep_1 = (void *)0x3333;
        void *wep_2 = (void *)0x4444;
        int first = 0;
        sh_script_weapon_arm_intro(ply_a, decl_a, "weapon/player/shotgun", SH_INTRO_FORCE_ON);
        CHECK(sh_script_weapon_query_intro(ply_a, wep_1, decl_a, "weapon/player/shotgun", 1, &mode, &first));
        CHECK(mode == SH_INTRO_FORCE_ON && first == 1);
        CHECK(sh_script_weapon_query_intro(ply_a, wep_1, decl_a, "weapon/player/shotgun", 0, &mode, &first));
        CHECK(mode == SH_INTRO_FORCE_ON && first == 0);
        /* Once engine starts bringup_intro and latches played_intro=1, override retires. */
        CHECK(!sh_script_weapon_query_intro(ply_a, wep_1, decl_a, "weapon/player/shotgun", 1, &mode, &first));
        CHECK(sh_script_weapon_intro_override_count() == 0);

        /* Switching to a different weapon retires a previously bound FORCE_OFF override. */
        sh_script_weapon_arm_intro(ply_a, decl_a, "weapon/player/shotgun", SH_INTRO_FORCE_OFF);
        CHECK(sh_script_weapon_query_intro(ply_a, wep_1, decl_a, "weapon/player/shotgun", 0, &mode, &first));
        CHECK(mode == SH_INTRO_FORCE_OFF && first == 1);
        CHECK(sh_script_weapon_query_intro(ply_a, wep_1, decl_a, "weapon/player/shotgun", 1, &mode, &first));
        CHECK(mode == SH_INTRO_FORCE_OFF && first == 0);
        CHECK(!sh_script_weapon_query_intro(ply_a, wep_2, decl_a, "weapon/player/shotgun", 0, &mode, &first));
        CHECK(sh_script_weapon_intro_override_count() == 0);
    }

    /* Lua ply:give_weapon(def, { play_intro = true, ammo = 14 }) */
    {
        sh_script_mod_desc mod = { "weap_intro", "Weapon Intro Test" };
        init_fake_world();
        g_src = k_give_opts_script;
        CHECK(sh_script_map_start(&mod, 1, src, 720, 0.0) == 1);
        sh_script_tick(1.0, 0.016);
        CHECK(sh_script_status("weap_intro") == SH_SCRIPT_RUNNING);
        CHECK(g_ents[0].last_ammo_for_clip == 14);
        CHECK(strcmp(g_ents[0].last_ammo_for_wep, "weapon/player/shotgun") == 0);
        CHECK(strcmp(g_ents[0].weapon, "weapon/player/shotgun") == 0);
        CHECK(sh_script_weapon_consume_intro(&g_ents[0], NULL, "weapon/player/shotgun", &mode));
        CHECK(mode == SH_INTRO_FORCE_ON);
        sh_script_map_end();
        CHECK(sh_script_weapon_intro_override_count() == 0);
    }
}

static int w_weapon_spin_impulse(void *ply, float dps, float target_delta)
{
    fake_ent *fe = (fake_ent *)ply;
    if (!fe || !fe->alive) return 0;
    fe->spin_calls++;
    fe->last_spin_dps = dps;
    fe->last_spin_target = target_delta;
    return 1;
}

static void run_weapon_props_and_spin_tests(const sh_script_source *src)
{
    static const char *k_props_script =
        "api = 1\n"
        "local step = 0\n"
        "on.map_start(function()\n"
        "    every(0.01, function()\n"
        "        local p = player.all()[1]\n"
        "        assert(p ~= nil, 'no player')\n"
        "        step = step + 1\n"
        "        if step == 1 then\n"
        "            assert(p:weapon_prop('enable_mod_switching') == false, 'enable_mod_switching')\n"
        "            assert(p:weapon_prop('play_pickup_animation') == true, 'play_pickup_animation')\n"
        "            assert(p:weapon_prop('starting_ammo') == 14, 'starting_ammo')\n"
        "            assert(p:weapon_prop('nonexistent') == nil, 'nonexistent')\n"
        "            local all = p:weapon_props()\n"
        "            assert(all.enable_mod_switching == false and all.starting_ammo == 14, 'all')\n"
        "            assert(p:weapon_spin_impulse(0, 360) == true, 'spin')\n"
        "            assert(p:swap_weapon_variant(native('weapon/player/test_mod_b'), { instant = true, action = 'sub_b/generic_unhide_mod_select' }) == true, 'swap')\n"
        "        elseif step == 2 then\n"
        "            assert(p:weapon_prop('enable_mod_switching') == false, 'prop2 enable')\n"
        "            assert(p:weapon_prop('play_pickup_animation') == true, 'prop2 pickup')\n"
        "        end\n"
        "    end)\n"
        "end)\n";
    sh_script_mod_desc mod = { "weap_props", "Weapon Props Test" };
    sh_node_prop_entry entries[3];
    sh_node_prop_bag bag = {0};

    init_fake_world();
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/test_mod_a");
    g_ents[0].hands_pending_action = 10; /* simulate HandsSelectWeapon instant=1 queueing pending bringdown */
    g_src = k_props_script;

    memset(entries, 0, sizeof entries);
    strcpy_s(entries[0].name, sizeof entries[0].name, "enable_mod_switching");
    entries[0].kind = SH_NODE_PROP_BOOL; entries[0].b = 0;
    strcpy_s(entries[1].name, sizeof entries[1].name, "play_pickup_animation");
    entries[1].kind = SH_NODE_PROP_BOOL; entries[1].b = 1;
    strcpy_s(entries[2].name, sizeof entries[2].name, "starting_ammo");
    entries[2].kind = SH_NODE_PROP_INT; entries[2].i = 14;
    bag.items = entries;
    bag.count = 3;
    bag.cap = 3;

    CHECK(sh_script_map_start(&mod, 1, src, 400, 0.0) == 1);
    sh_script_weapon_set_props(1, "weapon/player/test_mod_a", &bag);

    /* Tick 1: reads weapon_prop, calls weapon_spin_impulse(0, 360), swaps while pending_action==10.
     * Because pending_action!=0, the hands action must be DEFERRED rather than fired prematurely! */
    sh_script_tick(1.0, 0.016);
    if (sh_script_status("weap_props") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("weap_props");
        printf("FAIL weap_props tick1 stop line: %s\n", sl ? sl : "(none)");
        free(sl);
    }
    CHECK(sh_script_status("weap_props") == SH_SCRIPT_RUNNING);
    CHECK(g_ents[0].spin_calls == 1 && g_ents[0].last_spin_dps == 0.0f && g_ents[0].last_spin_target == 360.0f);
    CHECK(sh_script_weapon_pending_swaps() == 1);
    CHECK(strcmp(g_ents[0].hands_node, "generic_unhide_mod_select") != 0);

    /* Simulate idHands::Update completing pending bringdown and entering sub_b/bringup. */
    g_ents[0].hands_pending_action = 0;
    strcpy_s(g_ents[0].hands_subweb, sizeof g_ents[0].hands_subweb, "sub_b");
    strcpy_s(g_ents[0].hands_node, sizeof g_ents[0].hands_node, "bringup");
    sh_script_weapon_tick();
    CHECK(sh_script_weapon_pending_swaps() == 0);
    CHECK(strcmp(g_ents[0].hands_subweb, "sub_b") == 0);
    CHECK(strcmp(g_ents[0].hands_node, "generic_unhide_mod_select") == 0);

    /* Tick 2: verifies weapon_prop propagated onto test_mod_b! */
    sh_script_tick(1.05, 0.05);
    if (sh_script_status("weap_props") != SH_SCRIPT_RUNNING) {
        char *sl = sh_script_stop_line_dup("weap_props");
        printf("FAIL weap_props tick2 stop line: %s\n", sl ? sl : "(none)");
        free(sl);
    }
    CHECK(sh_script_status("weap_props") == SH_SCRIPT_RUNNING);

    sh_script_map_end();
    CHECK(sh_script_weapon_get_props(1, "weapon/player/test_mod_a") == NULL);
    CHECK(sh_script_weapon_get_props(1, "weapon/player/test_mod_b") == NULL);
}

/* Native-shaped clip objects exercise the same include/exclude and clamp
 * paths the two verified engine adapters use after a physical grant. */
typedef struct {
    void **vtable;
    unsigned char pad[0x30 - sizeof(void *)];
    void *decl;
    int count, maximum, writes;
} native_ammo;

static native_ammo *test_clip[2];
static int test_capacity[2];
static void *test_clip_for_mode(void *w, int mode) { (void)w; return test_clip[mode]; }
static int test_capacity_for_mode(void *w, int mode) { (void)w; return test_capacity[mode]; }
static int test_count(void *a) { return ((native_ammo *)a)->count; }
static int test_max(void *a) { return ((native_ammo *)a)->maximum; }
static void test_set(void *a, int value, unsigned char force)
{
    native_ammo *item = (native_ammo *)a;
    CHECK(force == 1);
    item->count = value;
    item->writes++;
}
static void *test_find_by_decl(void *inventory, const void *decl)
{
    native_ammo *item = *(native_ammo **)inventory;
    return item && item->decl == decl ? item : NULL;
}

static void test_native_magazine_acquisition(void)
{
    void *wv[0x400 / sizeof(void *)] = {0}, *av[0xb0 / sizeof(void *)] = {0};
    void *weapon[0x1a38 / sizeof(void *)] = {0}, *weapon_decl[0x500 / sizeof(void *)] = {0};
    void *ammo_decl[0x340 / sizeof(void *)] = {0};
    native_ammo clip = { av, {0}, ammo_decl, 80, 80, 0 };
    native_ammo reserve = { av, {0}, ammo_decl, 80, 80, 0 }, *inventory = &reserve;
    wv[SH_WEAPON_VT_AMMO_ITEM / sizeof(void *)] = (void *)test_clip_for_mode;
    av[0x90 / sizeof(void *)] = (void *)test_count;
    av[0x98 / sizeof(void *)] = (void *)test_max;
    av[0xa8 / sizeof(void *)] = (void *)test_set;
    weapon[0] = wv;
    weapon[0x30 / sizeof(void *)] = weapon_decl;
    test_clip[0] = &clip;
    test_capacity[0] = 12;
    sh_weapon_finish_acquisition(NULL, weapon, &inventory, test_find_by_decl, test_capacity_for_mode);
    CHECK(clip.count == 12 && clip.writes == 1 && reserve.count == 80 && !reserve.writes);

    clip.count = 3;
    sh_weapon_finish_acquisition(weapon, weapon, &inventory, test_find_by_decl, test_capacity_for_mode);
    sh_weapon_finish_acquisition(NULL, NULL, &inventory, test_find_by_decl, test_capacity_for_mode);
    CHECK(clip.count == 3 && clip.writes == 1 && reserve.count == 80);

    clip.count = 54;
    ((unsigned char *)weapon_decl)[0x4b9] = 1;
    sh_weapon_finish_acquisition(NULL, weapon, &inventory, test_find_by_decl, test_capacity_for_mode);
    ((unsigned char *)weapon_decl)[0x4b9] = 0;
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = ammo_decl;
    sh_weapon_finish_acquisition(NULL, weapon, &inventory, test_find_by_decl, test_capacity_for_mode);
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = NULL;
    inventory = &clip;
    sh_weapon_finish_acquisition(NULL, weapon, &inventory, test_find_by_decl, test_capacity_for_mode);
    CHECK(clip.count == 54 && clip.writes == 1);
    inventory = NULL; /* The matching reserve can have run out. */
    weapon_decl[0x480 / sizeof(void *)] = weapon_decl;
    test_clip[1] = &clip;
    test_capacity[1] = 4; /* Mode 1 aliases the same clip; retain the selected capacity. */
    sh_weapon_finish_acquisition(NULL, weapon, &inventory, test_find_by_decl, test_capacity_for_mode);
    CHECK(clip.count == 12 && clip.writes == 2);
}

static int native_reload_calls, native_reload_effect, transfer_limit, same_mod;
static int test_reload_amount(void *weapon) { (void)weapon; return transfer_limit; }
static int test_authored_pair(const void *weapon, const void *ammo) { return weapon && ammo && same_mod; }
static const void *expected_pickup_decl;
static unsigned char test_pickup_gate(void *component, void *actor)
{
    const unsigned char *c = (const unsigned char *)component;
    CHECK(actor == test_clip);
    CHECK(*(const void *const *)(c + 0x30) == expected_pickup_decl);
    return c[0x28] && c[0x114] == 90;
}

static void test_private_ammo_pickup(void)
{
    void *wv[0x400 / sizeof(void *)] = {0};
    void *weapon[0x1c00 / sizeof(void *)] = {0}, *weapon_decl[0x500 / sizeof(void *)] = {0};
    void *ammo_decl[0x340 / sizeof(void *)] = {0}, *other_decl[0x340 / sizeof(void *)] = {0};
    void *component[0x130 / sizeof(void *)] = {0}, *data[0x130 / sizeof(void *)] = {0};
    struct { void *decl; int count, rand_count; unsigned char force_count; } alt = {ammo_decl, 40, 5, 1};
    sh_weapon_pickup_entry row;
    native_ammo clip = {NULL, {0}, ammo_decl, 3, 90, 0}, reserve = {NULL, {0}, ammo_decl, 17, 90, 0};
    native_ammo *inventory = &reserve;
    CHECK(sizeof row == 24 && sizeof alt == 24);
    wv[SH_WEAPON_VT_AMMO_ITEM / sizeof(void *)] = (void *)test_clip_for_mode;
    weapon[0] = wv;
    weapon[0x30 / sizeof(void *)] = weapon_decl;
    component[0x30 / sizeof(void *)] = weapon_decl;
    *(int *)((char *)component + 0x38) = 1;
    component[0x118 / sizeof(void *)] = data;
    data[0x120 / sizeof(void *)] = &alt;
    *(int *)((char *)data + 0x128) = 1;
    test_clip[0] = &clip;
    test_capacity[0] = 11;
    same_mod = 1;
#define ALT(equipped) sh_weapon_pickup_alternate(component, equipped, &inventory, test_find_by_decl, \
                                                 test_capacity_for_mode, test_authored_pair, &row)
    CHECK(ALT(weapon));
    CHECK(row.decl == ammo_decl && row.count == 40 && row.count_specifier == 0 &&
          row.rand_count == 5 && row.force_count == 1);
    expected_pickup_decl = ammo_decl;
    ((unsigned char *)component)[0x114] = 90;
    CHECK(!sh_weapon_pickup_gate(component, test_clip, &row, test_pickup_gate));
    ((unsigned char *)component)[0x28] = 1;
    CHECK(sh_weapon_pickup_gate(component, test_clip, &row, test_pickup_gate));
    CHECK(component[0x30 / sizeof(void *)] == weapon_decl && *(int *)((char *)component + 0x38) == 1);
    expected_pickup_decl = weapon_decl;
    CHECK(sh_weapon_pickup_gate(component, test_clip, NULL, test_pickup_gate));
    CHECK(!ALT(NULL)); /* First physical grant. */
    component[0x30 / sizeof(void *)] = other_decl;
    CHECK(!ALT(weapon)); /* Different weapon trade. */
    component[0x30 / sizeof(void *)] = weapon_decl;
    alt.decl = other_decl;
    CHECK(!ALT(weapon));
    alt.decl = ammo_decl;
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = other_decl;
    CHECK(!ALT(weapon));
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = NULL;
    same_mod = 0;
    CHECK(!ALT(weapon));
    same_mod = 1;
    inventory = &clip;
    CHECK(!ALT(weapon));
    inventory = NULL;
    CHECK(ALT(weapon));
    *(int *)((char *)data + 0x128) = 2;
    CHECK(!ALT(weapon));
    CHECK(clip.count == 3 && reserve.count == 17 && !clip.writes && !reserve.writes);
#undef ALT
}

static native_ammo *reject_debit;
static void test_add(void *a, int amount, unsigned char force)
{
    native_ammo *item = (native_ammo *)a;
    int count = item->count + amount;
    if (item == reject_debit && amount < 0) return;
    test_set(a, count > item->maximum ? item->maximum : count, force);
}
static void test_native_reload(void *weapon, int mode, void *inv)
{
    int *states = (int *)((unsigned char *)weapon + SH_WEAPON_RELOAD_STATES_OFF);
    native_ammo *reserve = inv ? *(native_ammo **)inv : NULL;
    native_reload_calls++;
    if (mode < 0 || mode > 1 || states[mode] != 3) return;
    states[mode] = 0;
    switch (native_reload_effect) {
    case 1: test_clip[mode]->count++; reserve->count--; break;
    case 2: reserve->count--; break;
    case 3: *(native_ammo **)inv = NULL; break;
    }
}

static void test_native_magazine_reload(void)
{
    void *wv[0x400 / sizeof(void *)] = {0}, *av[0xb0 / sizeof(void *)] = {0};
    void *weapon[0x1c00 / sizeof(void *)] = {0}, *weapon_decl[0x500 / sizeof(void *)] = {0};
    void *ammo_decl[0x340 / sizeof(void *)] = {0};
    int *state = (int *)((unsigned char *)weapon + SH_WEAPON_RELOAD_STATES_OFF);
    native_ammo clip = { av, {0}, ammo_decl, 5, 60, 0 }, reserve = { av, {0}, ammo_decl, 48, 80, 0 };
    native_ammo *inventory = &reserve;
    wv[SH_WEAPON_VT_AMMO_ITEM / sizeof(void *)] = (void *)test_clip_for_mode;
    av[0x90 / sizeof(void *)] = (void *)test_count;
    av[0x98 / sizeof(void *)] = (void *)test_max;
    av[0xa0 / sizeof(void *)] = (void *)test_add;
    weapon[0] = wv;
    weapon[0x30 / sizeof(void *)] = weapon_decl;
    test_clip[0] = &clip;
    test_capacity[0] = 11;
    same_mod = 1;
    transfer_limit = -1;
    native_reload_effect = native_reload_calls = 0;
#define SHOULD_RELOAD() sh_weapon_empty_magazine_reserve(weapon, &inventory, test_find_by_decl, test_capacity_for_mode, test_authored_pair)
    CHECK(!SHOULD_RELOAD());
    clip.count = 0;
    CHECK(SHOULD_RELOAD() == &reserve);
    reserve.count = 0;
    CHECK(!SHOULD_RELOAD());
    reserve.count = 48;
    same_mod = 0;
    CHECK(!SHOULD_RELOAD());
    same_mod = 1;
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = ammo_decl;
    CHECK(!SHOULD_RELOAD());
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = NULL;
    clip.count = 5;
#undef SHOULD_RELOAD
#define RELOAD(mode, inventory_ptr) sh_weapon_reload_for_mode(weapon, mode, inventory_ptr, test_native_reload, \
                                        test_find_by_decl, test_capacity_for_mode, test_reload_amount, test_authored_pair)
    state[0] = 3;
    RELOAD(0, &inventory);
    CHECK(clip.count == 11 && reserve.count == 42 && native_reload_calls == 1);
    RELOAD(0, &inventory);
    CHECK(clip.writes == 1 && reserve.writes == 1 && native_reload_calls == 2);

    clip.count = 0; state[0] = 3; transfer_limit = 2;
    RELOAD(0, &inventory);
    CHECK(clip.count == 2 && reserve.count == 40);
    state[0] = 3; reserve.count = 1;
    RELOAD(0, &inventory);
    CHECK(clip.count == 3 && reserve.count == 0);
    state[0] = 3;
    RELOAD(0, &inventory);
    CHECK(clip.count == 3 && reserve.count == 0);
    state[0] = 3; reserve.count = 15; transfer_limit = 0;
    RELOAD(0, &inventory);
    CHECK(clip.count == 3 && reserve.count == 15);
    state[0] = 3; transfer_limit = -1; clip.maximum = 5;
    RELOAD(0, &inventory);
    CHECK(clip.count == 5 && reserve.count == 13);
    clip.maximum = 60; same_mod = 0; state[0] = 3;
    RELOAD(0, &inventory);
    CHECK(clip.count == 5 && reserve.count == 13);
    same_mod = 1; state[0] = 2;
    RELOAD(0, &inventory);
    CHECK(clip.count == 5 && reserve.count == 13);
    state[0] = 3; native_reload_effect = 1;
    RELOAD(0, &inventory);
    CHECK(clip.count == 6 && reserve.count == 12);
    state[0] = 3; native_reload_effect = 2;
    RELOAD(0, &inventory);
    CHECK(clip.count == 6 && reserve.count == 11);
    state[0] = 3; native_reload_effect = 3;
    RELOAD(0, &inventory);
    CHECK(clip.count == 6 && reserve.count == 11 && inventory == NULL);
    state[0] = 3; native_reload_effect = 0; inventory = &reserve;
    ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = ammo_decl;
    RELOAD(0, &inventory);
    CHECK(clip.count == 6 && reserve.count == 11);
    state[0] = 3; ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = NULL;
    RELOAD(0, NULL);
    CHECK(clip.count == 6 && reserve.count == 11);
    reject_debit = &reserve; state[0] = 3;
    RELOAD(0, &inventory);
    CHECK(clip.count == 6 && reserve.count == 11);
    reject_debit = NULL;
    state[1] = 3; test_clip[1] = &clip; test_capacity[1] = 8;
    weapon_decl[0x480 / sizeof(void *)] = weapon_decl;
    RELOAD(1, &inventory);
    CHECK(clip.count == 8 && reserve.count == 9 && state[1] == 0);
#undef RELOAD
}

static void *test_inv_get(void *inv, int idx) { return ((void **)inv)[idx]; }
static void *test_wep_ptr_for_check;
static int test_is_wep(void *item) { return item && item == test_wep_ptr_for_check ? 1 : 0; }

static void test_weapon_wheel_and_clip_max(void)
{
    /* 1. Exact 0x20-byte struct layout of idHudWeaponSelectorInfo::weaponData_t. */
    CHECK(sizeof(sh_wheel_slot) == 0x20u);

    /* 2. Weapon wheel slot allocation: Page 0 unowned preference, dedup, multi-custom, Page 1, tail, 16-slot cap. */
    {
        sh_wheel_slot slots[SH_HUD_WEAPON_SEL_MAX];
        int stock_decls[15], custom_decls[20];
        int num = 15, i, s;
        memset(slots, 0, sizeof slots);
        /* Stock masterWeaponList populates 15 slots; player owns slot 0 (shotgun) and slot 2 (HAR). */
        for (i = 0; i < 15; i++) slots[i].master_decl = &stock_decls[i];
        slots[0].weapon_decl = &stock_decls[0]; slots[0].owned = 1;
        slots[2].weapon_decl = &stock_decls[2]; slots[2].owned = 1;

        /* Already-present weapon must be skipped (-1). */
        CHECK(sh_weapon_wheel_alloc_slot(slots, &num, &stock_decls[2]) == -1);
        CHECK(num == 15);

        /* First custom weapon gets first unowned Page 0 slot (index 1). */
        s = sh_weapon_wheel_alloc_slot(slots, &num, &custom_decls[0]);
        CHECK(s == 1 && num == 15);
        slots[s].weapon_decl = &custom_decls[0]; slots[s].owned = 1;

        /* Second custom weapon gets next unowned Page 0 slot (index 3), no collision. */
        s = sh_weapon_wheel_alloc_slot(slots, &num, &custom_decls[1]);
        CHECK(s == 3 && num == 15);
        slots[s].weapon_decl = &custom_decls[1]; slots[s].owned = 1;

        /* Fill remaining Page 0 slots (4, 5, 6, 7), then Page 1 (8..14), then tail (15). */
        for (i = 2; i < 14; i++) {
            s = sh_weapon_wheel_alloc_slot(slots, &num, &custom_decls[i]);
            CHECK(s >= 0 && s < SH_HUD_WEAPON_SEL_MAX);
            slots[s].weapon_decl = &custom_decls[i]; slots[s].owned = 1;
        }
        CHECK(num == 16);
        /* All 16 slots are now occupied; 17th weapon must return -1 without overflowing. */
        CHECK(sh_weapon_wheel_alloc_slot(slots, &num, &custom_decls[15]) == -1);
        CHECK(num == 16);

        /* QuickFlip wedge resolution: Page 0 wedge 1 -> custom_decls[0], Page 1 wedge 0 -> slot 8. */
        CHECK(sh_weapon_wheel_resolve_wedge(slots, num, 0, 1) == &custom_decls[0]);
        CHECK(sh_weapon_wheel_resolve_wedge(slots, num, 0, 3) == &custom_decls[1]);
        CHECK(sh_weapon_wheel_resolve_wedge(slots, num, 1, 0) == slots[8].weapon_decl);

        /* Cross-page fallback when Page 0 wedge 1 is empty but Page 1 wedge 1 (slot 9) is owned. */
        slots[1].weapon_decl = NULL; slots[1].owned = 0;
        CHECK(sh_weapon_wheel_resolve_wedge(slots, num, 0, 1) == slots[9].weapon_decl);
        slots[9].weapon_decl = NULL; slots[9].owned = 0;
        CHECK(sh_weapon_wheel_resolve_wedge(slots, num, 0, 1) == NULL);
    }

    /* 3. Wheel ammoCount calculation (clip+reserve vs noAmmoCache vs !usesAmmo + low/empty flags). */
    {
        uint8_t low = 0, empty = 0;
        CHECK(sh_weapon_wheel_compute_ammo(1, 1, 0, 71, 355, 30, 0, &low, &empty) == 426 && !low && !empty);
        CHECK(sh_weapon_wheel_compute_ammo(1, 1, 0, 10, 15, 30, 0, &low, &empty) == 25 && low && !empty);
        CHECK(sh_weapon_wheel_compute_ammo(1, 1, 0, 0, 0, 30, 0, &low, &empty) == 0 && low && empty);
        CHECK(sh_weapon_wheel_compute_ammo(1, 1, 0, 0, 0, 30, 1, &low, &empty) == 0 && !low && !empty);
        CHECK(sh_weapon_wheel_compute_ammo(1, 1, 1, 71, 355, 30, 0, &low, &empty) == 71 && !low && !empty);
        CHECK(sh_weapon_wheel_compute_ammo(0, 1, 0, 71, 355, 30, 0, &low, &empty) == -1 && !low && !empty);
        CHECK(sh_weapon_wheel_compute_ammo(1, 0, 0, 71, 355, 30, 0, &low, &empty) == -1 && !low && !empty);
    }

    /* 4. Bug 2 root fix: idAmmoItem::GetMaxCount caps private magazine clip at GetClipSize (71)
     *    while leaving reserve stack at ammoDecl->maxCount (355), preventing respawn overfill
     *    and preserving reload eligibility. */
    {
        void *wv[0x400 / sizeof(void *)] = {0}, *av[0xb0 / sizeof(void *)] = {0};
        void *weapon[0x1c00 / sizeof(void *)] = {0}, *weapon_decl[0x500 / sizeof(void *)] = {0};
        void *ammo_decl[0x340 / sizeof(void *)] = {0};
        native_ammo clip = { av, {0}, ammo_decl, 71, 355, 0 };
        native_ammo reserve = { av, {0}, ammo_decl, 355, 355, 0 };
        void *inv_items[2] = { weapon, &reserve };
        native_ammo *inv_reserve = &reserve;
        int *state = (int *)((unsigned char *)weapon + SH_WEAPON_RELOAD_STATES_OFF);
        int clip_max, res_max;

        wv[SH_WEAPON_VT_AMMO_ITEM / sizeof(void *)] = (void *)test_clip_for_mode;
        test_wep_ptr_for_check = weapon;
        av[0x90 / sizeof(void *)] = (void *)test_count;
        av[0x98 / sizeof(void *)] = (void *)test_max;
        av[0xa0 / sizeof(void *)] = (void *)test_add;
        av[0xa8 / sizeof(void *)] = (void *)test_set;
        weapon[0] = wv;
        weapon[0x30 / sizeof(void *)] = weapon_decl;
        test_clip[0] = &clip;
        test_clip[1] = NULL;
        test_capacity[0] = 71;
        same_mod = 1;
        transfer_limit = -1;
        native_reload_effect = 0;

        /* Clip returns 71; reserve returns 355. */
        clip_max = sh_weapon_ammo_clip_max_count(&clip, 355, inv_items, 2,
                                                 test_inv_get, test_is_wep,
                                                 test_capacity_for_mode, test_authored_pair);
        res_max  = sh_weapon_ammo_clip_max_count(&reserve, 355, inv_items, 2,
                                                 test_inv_get, test_is_wep,
                                                 test_capacity_for_mode, test_authored_pair);
        CHECK(clip_max == 71);
        CHECK(res_max == 355);

        /* Simulated idPlayer::Respawn / SetOwner / AmmoRefill: clip->SetCount(clip->GetMaxCount(), 1). */
        test_set(&clip, clip_max, 1);
        CHECK(clip.count == 71 && reserve.count == 355);

        /* Fire 1 round (70 | 355) -> manual reload must stay eligible and restore 71 | 354. */
        clip.count = 70;
        state[0] = 3;
        sh_weapon_reload_for_mode(weapon, 0, &inv_reserve, test_native_reload,
                                  test_find_by_decl, test_capacity_for_mode,
                                  test_reload_amount, test_authored_pair);
        CHECK(clip.count == 71 && reserve.count == 354);

        /* Stock / noAmmoCache == 1 weapon keeps native maxCount (355). */
        ((unsigned char *)weapon_decl)[SH_DECL_WEAPON_NO_CACHE_OFF] = 1;
        CHECK(sh_weapon_ammo_clip_max_count(&clip, 355, inv_items, 2,
                                            test_inv_get, test_is_wep,
                                            test_capacity_for_mode, test_authored_pair) == 355);
        ((unsigned char *)weapon_decl)[SH_DECL_WEAPON_NO_CACHE_OFF] = 0;

        /* Shared ammo pool keeps native maxCount (355) and never recurses into GetClipSize. */
        ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = ammo_decl;
        CHECK(sh_weapon_ammo_clip_max_count(&clip, 355, inv_items, 2,
                                            test_inv_get, test_is_wep,
                                            test_capacity_for_mode, test_authored_pair) == 355);
        ammo_decl[SH_DECL_AMMO_SHARED_POOL_OFF / sizeof(void *)] = NULL;

        /* Unauthored (stock) weapon keeps native maxCount (355). */
        same_mod = 0;
        CHECK(sh_weapon_ammo_clip_max_count(&clip, 355, inv_items, 2,
                                            test_inv_get, test_is_wep,
                                            test_capacity_for_mode, test_authored_pair) == 355);
        same_mod = 1;
    }
}

static void run_zoom_timing_tests(void)
{
    sh_zoom_track fov = {1000, 400, 1.0f / 400, 90.0f, 55.0f, 1000, 90.0f};
    sh_zoom_track blend = {1000, 400, 1.0f / 400, 0.0f, 1.0f, 1000, 0.0f};
    sh_zoom_track other = blend;
    CHECK(sh_weapon_retime_zoom(&fov, &blend, 1020, 200, 280));
    CHECK(fov.duration == 192 && blend.duration == 192);
    CHECK(fov.start == 1010 && blend.start == 1010);
    CHECK(fov.from == 90.0f && fov.to == 55.0f && other.duration == 400);
    CHECK(sh_weapon_retime_zoom(&fov, &blend, 1040, 200, 280));
    CHECK(blend.start == 1010 && fov.start == 1010);

    blend.from = 1.0f;
    blend.to = 0.0f;
    CHECK(sh_weapon_retime_zoom(&fov, &blend, 1040, 200, 280));
    CHECK(blend.duration == 269 && fov.duration == 269);

    /* Half an exit on the game's 960-tick clock. The second call must neither
     * restart the curve nor touch the completed native FOV track. */
    blend.from = 0.5f;
    blend.to = 0.0f;
    fov.duration = 10;
    CHECK(sh_weapon_retime_zoom(&fov, &blend, 1040, 200, 280));
    CHECK(blend.duration == 134 && fov.duration == 10);
    CHECK(fabsf(blend.inverse - 1.0f / 134) < 0.00001f);
    CHECK(sh_weapon_retime_zoom(&fov, &blend, 1050, 200, 0));
    CHECK(blend.duration == 0 && blend.value == 0.0f && blend.from == blend.to);
    CHECK(!sh_weapon_retime_zoom(&fov, &other, 1050, -1, 280));
    CHECK(other.duration == 400);
}

static int g_fake_resize_calls = 0;
static void fake_level_stats_resize(void *list_hdr)
{
    uint8_t *hdr = (uint8_t *)list_hdr;
    int32_t size = *(int32_t *)(hdr + 0x0Cu);
    int16_t gran = *(int16_t *)(hdr + 0x10u);
    g_fake_resize_calls++;
    if (hdr[0x13u] == 1u) return; /* fixed static refuses growth, matching engine Realloc */
    if (hdr[0x13u] == 2u) hdr[0x13u] = 0u; /* inline-promotable flips to heap-owned */
    *(int32_t *)(hdr + 0x0Cu) = size + (gran > 0 ? gran : 1);
}

static void test_level_stats_growth_and_emp_stun(sh_script_source *src)
{
    uint8_t fake_ls[0x28];
    uint8_t entries[20 * SH_WEAP_LEVEL_STATS_ENTRY_STRIDE];
    const void *decl_a = (const void *)0x1111;
    const void *decl_new = (const void *)0x2222;
    int i;
    memset(fake_ls, 0, sizeof fake_ls);
    memset(entries, 0, sizeof entries);
    for (i = 0; i < 20; ++i)
        *(const void **)(entries + (size_t)i * SH_WEAP_LEVEL_STATS_ENTRY_STRIDE) = (const void *)(uintptr_t)(0x1000 + i);
    *(const void **)(entries + 3 * SH_WEAP_LEVEL_STATS_ENTRY_STRIDE) = decl_a;

    *(uint8_t **)(fake_ls + 0x10u) = entries;
    *(int32_t *)(fake_ls + 0x18u) = 20;
    *(int32_t *)(fake_ls + 0x1Cu) = 20;
    *(int16_t *)(fake_ls + 0x20u) = 1;
    fake_ls[0x23u] = 1u; /* fixed static */

    /* Already-present weapon does not grow. */
    g_fake_resize_calls = 0;
    CHECK(!sh_weapon_level_stats_prepare_grow(fake_ls, decl_a, fake_level_stats_resize));
    CHECK(g_fake_resize_calls == 0 && fake_ls[0x23u] == 1u);

    /* Full 20-entry static list promotes listFlags 1 -> 2 -> 0 and grows by 16. */
    CHECK(sh_weapon_level_stats_prepare_grow(fake_ls, decl_new, fake_level_stats_resize));
    CHECK(g_fake_resize_calls == 1 && fake_ls[0x23u] == 0u);
    CHECK(*(int32_t *)(fake_ls + 0x1Cu) == 36);
    CHECK(*(int16_t *)(fake_ls + 0x20u) == 16);

    /* Room available -> no resize. */
    CHECK(!sh_weapon_level_stats_prepare_grow(fake_ls, decl_new, fake_level_stats_resize));
    CHECK(g_fake_resize_calls == 1);

    /* Post-Clear (0/0) list grows cleanly. */
    *(uint8_t **)(fake_ls + 0x10u) = NULL;
    *(int32_t *)(fake_ls + 0x18u) = 0;
    *(int32_t *)(fake_ls + 0x1Cu) = 0;
    CHECK(sh_weapon_level_stats_prepare_grow(fake_ls, decl_new, fake_level_stats_resize));
    CHECK(g_fake_resize_calls == 2 && *(int32_t *)(fake_ls + 0x1Cu) == 16);

    /* Cap at SH_WEAP_LEVEL_STATS_MAX_CAP stops growth. */
    *(int32_t *)(fake_ls + 0x1Cu) = SH_WEAP_LEVEL_STATS_MAX_CAP;
    CHECK(!sh_weapon_level_stats_prepare_grow(fake_ls, decl_new, fake_level_stats_resize));
    CHECK(g_fake_resize_calls == 2);

    /* Decode helper checks E8 relative call. */
    {
        uint8_t stub[SH_WEAP_LEVEL_STATS_RESIZE_OFF + 8];
        const uint8_t *target = NULL;
        int32_t rel = 0x703;
        memset(stub, 0x90, sizeof stub);
        stub[SH_WEAP_LEVEL_STATS_RESIZE_OFF] = 0xE8u;
        memcpy(stub + SH_WEAP_LEVEL_STATS_RESIZE_OFF + 1, &rel, sizeof rel);
        CHECK(sh_weapon_decode_level_stats_resize(stub, &target));
        CHECK(target == stub + SH_WEAP_LEVEL_STATS_RESIZE_OFF + 5 + rel);
    }

    /* emp_stun Lua API: works on AI, supports optional { fx = false }, returns false on player. */
    {
        sh_script_mod_desc mod = { "weap_emp", "EMP Stun Test" };
        g_emp_stun_calls = 0;
        g_emp_stun_last_enable = -1;
        g_emp_stun_last_fx = -1;
        g_emp_stun_last_ai = NULL;
        init_fake_world();
        g_src =
            "api = 1\n"
            "on.spawn('ai/imp', function(imp)\n"
            "    local p = player.all()[1]\n"
            "    assert(p and imp)\n"
            "    assert(p:emp_stun(true) == false)\n"
            "    assert(imp:emp_stun() == true)\n"
            "    assert(imp:emp_stun(true, { fx = false }) == true)\n"
            "    assert(imp:emp_stun(false) == true)\n"
            "end)\n";
        CHECK(sh_script_map_start(&mod, 1, src, 500, 0.0) == 1);
        CHECK(sh_script_handles_add_named(0, 2, "mods/weap_emp/ai/imp", NULL) != 0);
        sh_script_tick(1.0, 0.016);
        if (sh_script_status("weap_emp") != SH_SCRIPT_RUNNING) {
            char *sl = sh_script_stop_line_dup("weap_emp");
            printf("FAIL weap_emp stop line: %s\n", sl ? sl : "(none)");
            free(sl);
        }
        CHECK(sh_script_status("weap_emp") == SH_SCRIPT_RUNNING);
        sh_script_map_end();
        CHECK(g_emp_stun_calls == 3 && g_emp_stun_last_ai == &g_ents[1] && g_emp_stun_last_enable == 0);
    }
}

typedef struct test_weap_deploy_ctx {
    sh_script_handle ply_h;
    const char *wep1;
    const char *wep2;
} test_weap_deploy_ctx;

static int push_test_deploy(lua_State *L, void *raw)
{
    test_weap_deploy_ctx *c = (test_weap_deploy_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, c->wep1 ? c->wep1 : "");
    return 2;
}

static int push_test_holster(lua_State *L, void *raw)
{
    test_weap_deploy_ctx *c = (test_weap_deploy_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_pushstring(L, c->wep1 ? c->wep1 : "");
    lua_pushstring(L, c->wep2 ? c->wep2 : "");
    return 3;
}

typedef struct test_move_ctx {
    sh_script_handle ply_h;
} test_move_ctx;

static int push_test_move(lua_State *L, void *raw)
{
    test_move_ctx *c = (test_move_ctx *)raw;
    sh_script_push_entity(L, c->ply_h);
    lua_newtable(L);
    lua_pushnumber(L, 0.016);
    lua_setfield(L, -2, "dt");
    return 2;
}

typedef struct test_bdmg_ctx {
    sh_script_handle victim_h;
    int cancelled;
} test_bdmg_ctx;

static int push_test_bdmg(lua_State *L, void *raw)
{
    test_bdmg_ctx *c = (test_bdmg_ctx *)raw;
    sh_script_push_entity(L, c->victim_h);
    lua_newtable(L);
    return 2;
}

static int consume_test_bdmg(lua_State *L, int base, int nret, void *raw)
{
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        ((test_bdmg_ctx *)raw)->cancelled = 1;
        return 1;
    }
    return 0;
}

/* Test 9: Co-op cmd:key_held isolation + remote client modifier sync + client 1P APIs */
static void test_coop_cmd_key_held_and_client_1p_apis(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "coop_kh", "Coop Key Held Test" };
    sh_script_handle h_p1, h_p2;
    int fwd = 0, right = 0, up = 0, inh = 0;
    uint32_t btns = 0;

    init_fake_world();
    /* Make g_ents[2] Player 2 (remote co-op peer 1) */
    g_ents[2].id = 3;
    g_ents[2].alive = 1;
    g_ents[2].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[2].cls = "idPlayer";
    strcpy_s(g_ents[2].weapon, sizeof g_ents[2].weapon, "weapon/player/heavy_cannon");

    g_fake_local_ply = &g_ents[0];
    sh_script_api_set_net_input_mods(f_send_mods, f_peer_mods, f_player_peer, f_ensure_recv);

    /* 9a. Client-side edge-triggered modifier sync (sh_script_player_sync_client_mods) */
    sh_script_player_reset();
    g_fake_nsent_mod_pkts = 0;
    g_fake_local_vk_mask = 0;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    sh_script_player_sync_client_mods();
    CHECK(g_fake_nsent_mod_pkts == 0); /* 0 at map start when nothing held */
    g_fake_local_vk_mask = 1; /* hold LSHIFT */
    sh_script_player_sync_client_mods();
    CHECK(g_fake_nsent_mod_pkts == 1 && g_fake_sent_mod_pkts[0] == 0x01u);
    sh_script_player_sync_client_mods();
    CHECK(g_fake_nsent_mod_pkts == 1); /* no duplicate send while held */
    g_fake_local_vk_mask = 0; /* release LSHIFT */
    sh_script_player_sync_client_mods();
    CHECK(g_fake_nsent_mod_pkts == 2 && g_fake_sent_mod_pkts[1] == 0x00u);
    sh_script_set_realm(SH_API_REALM_SERVER);

    /* 9b. Host cmd:key_held isolation: Host holding SHIFT+SPACE must NEVER leak into Player 2,
     * and Player 2's synced SHIFT mask must report true ONLY for Player 2! */
    g_src =
        "api = 1\n"
        "p1_shift, p1_space = nil, nil\n"
        "p2_shift, p2_lshift, p2_rshift, p2_space = nil, nil, nil, nil\n"
        "on.before_player_input('kh_test', function(ply, cmd)\n"
        "    if ply == player.local_player() then\n"
        "        p1_shift = cmd:key_held('SHIFT')\n"
        "        p1_space = cmd:key_held('SPACE')\n"
        "    else\n"
        "        p2_shift  = cmd:key_held('SHIFT')\n"
        "        p2_lshift = cmd:key_held('LSHIFT')\n"
        "        p2_rshift = cmd:key_held('RSHIFT')\n"
        "        p2_space  = cmd:key_held('SPACE')\n"
        "    end\n"
        "end)\n"
        "on.hud_paint('kh_hud', function(h)\n"
        "    h.text(0, 0, string.format('p1=%s,%s p2=%s,%s,%s,%s',\n"
        "        tostring(p1_shift), tostring(p1_space),\n"
        "        tostring(p2_shift), tostring(p2_lshift), tostring(p2_rshift), tostring(p2_space)),\n"
        "        {color={1,1,1,1},scale=1,proportional=false})\n"
        "end)\n";

    CHECK(sh_script_map_start(&mod, 1, src, 901, 0.0) == 1);
    h_p1 = sh_script_api_handle_of(&g_ents[0]);
    h_p2 = sh_script_api_handle_of(&g_ents[2]);
    CHECK(h_p1 != 0 && h_p2 != 0);

    /* Case 1: Host holds physical SHIFT+SPACE, Peer 1 holds nothing (0x00) */
    g_fake_local_vk_mask = 3;
    g_fake_peer1_mods = 0x00u;
    sh_script_player_dispatch_ucmd(h_p1, &fwd, &right, &up, &btns, &inh);
    sh_script_player_dispatch_ucmd(h_p2, &fwd, &right, &up, &btns, &inh);
    sh_script_tick(1.0, 0.016);
    CHECK(find_hud_text("p1=true,true p2=false,false,false,false"));

    /* Case 2: Host releases physical keys, Peer 1 holds LSHIFT (0x01) */
    g_fake_local_vk_mask = 0;
    g_fake_peer1_mods = 0x01u;
    sh_script_player_dispatch_ucmd(h_p1, &fwd, &right, &up, &btns, &inh);
    sh_script_player_dispatch_ucmd(h_p2, &fwd, &right, &up, &btns, &inh);
    sh_script_tick(2.0, 0.016);
    CHECK(find_hud_text("p1=false,false p2=true,true,false,false"));
    sh_script_map_end();

    /* 9c. Client realm: set_view_kick & weapon_spin_impulse succeed ONLY on player.local_player() (p2)
     * and refuse/return false on remote Host player (p1)! */
    g_fake_local_ply = &g_ents[2]; /* Client machine: p2 is player.local_player()! */
    g_ents[2].nmeshes = 1;
    g_ents[2].meshes[0] = g_ents[0].meshes[1];
    g_ents[0].spin_calls = 0; g_ents[2].spin_calls = 0;
    g_ents[0].kick_active = 0; g_ents[2].kick_active = 0;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_src =
        "api = 1\n"
        "on.spawn('ai/imp', function() end)\n"
        "on.before_weapon_holster('wh', function() end)\n"
        "on.map_start(function()\n"
        "    local ps = player.all()\n"
        "    local p1, p2 = ps[1], ps[2]\n"
        "    assert(player.local_player() == p2 and player.local_player() ~= p1)\n"
        "    assert(p2:is_on_ground() == true and p2:is_crouching() == false)\n"
        "    assert(p2:view_angles() ~= nil)\n"
        "    assert(p1:set_view_kick({pitch=-2.5, yaw=1.0}) == false)\n"
        "    assert(p2:set_view_kick({pitch=-2.5, yaw=1.0}) == true)\n"
        "    local vk = p2:view_kick()\n"
        "    assert(vk and math.abs(vk.pitch + 2.5) < 0.01)\n"
        "    assert(p1:weapon_spin_impulse(360, 360) == false)\n"
        "    assert(p2:weapon_spin_impulse(360, 360) == true)\n"
        "    assert(not p1:hands_play_action('reload') and p2:hands_play_action('reload'))\n"
        "    assert(not p1:weapon_set_submesh('mod_scope', true))\n"
        "    assert(p2:weapon_set_submesh('mod_scope', true))\n"
        "    assert(p2:weapon_state() ~= nil)\n"
        "end)\n";
    CHECK(sh_script_map_start(&mod, 1, src, 902, 0.0) == 1);
    sh_script_tick(1.0, 0.016);
    CHECK(sh_script_status("coop_kh") == SH_SCRIPT_RUNNING);
    CHECK(g_ents[0].kick_active == 0 && g_ents[2].kick_active == 1);
    CHECK(g_ents[0].spin_calls == 0 && g_ents[2].spin_calls == 1);
    CHECK(!g_ents[0].meshes[1].visible && g_ents[2].meshes[0].visible);
    sh_script_map_end();
    CHECK(!g_ents[2].meshes[0].visible);
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_local_ply = &g_ents[0];
}

/* Test 10: 2-player co-op weapon.register & player.{water_volume,dodge} per-player state isolation */
static void test_coop_two_player_weapon_and_player_sdk_isolation(const sh_script_source *src)
{
    sh_script_mod_desc mod = { "coop_sdk", "Coop SDK Isolation Test" };
    sh_script_handle h_p1, h_p2;
    uint32_t mh = 0, ms = 0, sph = 0, sps = 0;
    int fwd = 0, right = 0, up = 0, inh = 0;
    uint32_t btns = 0;
    test_weap_deploy_ctx dctx;
    test_move_ctx mctx;
    test_bdmg_ctx bctx;

    init_fake_world();
    /* Player 1 (local Host HUD player) starts with stock shotgun; Player 2 starts with heavy_cannon */
    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/shotgun");
    g_ents[2].id = 3;
    g_ents[2].alive = 1;
    g_ents[2].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[2].cls = "idPlayer";
    strcpy_s(g_ents[2].weapon, sizeof g_ents[2].weapon, "weapon/player/heavy_cannon");
    g_ents[2].nmeshes = 2;
    g_ents[2].meshes[0].slot = SH_HANDS_SLOT_RIGHT; strcpy_s(g_ents[2].meshes[0].name, 64, "mod_missiles"); g_ents[2].meshes[0].visible = 1;
    g_ents[2].meshes[1].slot = SH_HANDS_SLOT_RIGHT; strcpy_s(g_ents[2].meshes[1].name, 64, "mod_scope");    g_ents[2].meshes[1].visible = 0;
    g_fake_local_ply = &g_ents[0];

    g_src =
        "api = 1\n"
        "local weapon = require('weapon')\n"
        "local kit = require('player')\n"
        "p1_shots, p2_shots = 0, 0\n"
        "hc = weapon.register('weapon/player/heavy_cannon', {\n"
        "    cooldown = 0.5,\n"
        "    mod_swap_button = 'RELOAD',\n"
        "    mod_swap_cooldown = 0.05,\n"
        "    hide_stock_reticle = true,\n"
        "    heat_per_shot = 0.6,\n"
        "    heat_decay = 0.0,\n"
        "    overheat_threshold = 1.0,\n"
        "    overheat_cooldown = 5.0,\n"
        "    mods = {\n"
        "        {\n"
        "            name = 'micro_missiles',\n"
        "            decl = native('weapon/player/heavy_cannon'),\n"
        "            submeshes = { mod_missiles = true, mod_scope = false },\n"
        "            primary_fire = function(ply)\n"
        "                if ply == player.local_player() then p1_shots = p1_shots + 1 else p2_shots = p2_shots + 1 end\n"
        "                return false\n"
        "            end,\n"
        "            reticle = { gap = 8, length = 10 },\n"
        "        },\n"
        "        {\n"
        "            name = 'precision_bolt',\n"
        "            decl = native('weapon/player/heavy_cannon_pb'),\n"
        "            submeshes = { mod_missiles = false, mod_scope = true },\n"
        "            primary_fire = function(ply)\n"
        "                if ply == player.local_player() then p1_shots = p1_shots + 1 else p2_shots = p2_shots + 1 end\n"
        "                return false\n"
        "            end,\n"
        "            reticle = { gap = 4, length = 14 },\n"
        "        },\n"
        "    },\n"
        "})\n"
        "wv = kit.water_volume({ mins = { -50, -50, -50 }, maxs = { 50, 50, 50 }, key = 'coop_wv' })\n"
        "dg = kit.dodge({ impulse = 10, lift = 2, iframes = 0.4, cooldown = 1.0, key = 'coop_dg' })\n"
        "on.input('trigger_p1_dodge', function()\n"
        "    local ps = player.all()\n"
        "    assert(dg.trigger(ps[1], { 1, 0 }) == true)\n"
        "    assert(dg.in_iframes(ps[1]) == true and dg.in_iframes(ps[2]) == false)\n"
        "    assert(dg.trigger(ps[1], { 1, 0 }) == false)\n" /* P1 on cooldown */
        "    assert(dg.trigger(ps[2], { 0, 1 }) == true)\n"  /* P2 independent cooldown! */
        "    assert(dg.in_iframes(ps[2]) == true)\n"
        "end)\n"
        "on.hud_paint('coop_diag', function(h)\n"
        "    local ps = player.all()\n"
        "    h.text(0, 0, string.format('s1=%d s2=%d oh1=%s oh2=%s m1=%s m2=%s w1=%s w2=%s',\n"
        "        p1_shots, p2_shots,\n"
        "        tostring(hc:is_overheated(ps[1])), tostring(hc:is_overheated(ps[2])),\n"
        "        tostring(hc:mod_name(ps[1])), tostring(hc:mod_name(ps[2])),\n"
        "        tostring(wv.is_inside(ps[1])), tostring(wv.is_inside(ps[2]))),\n"
        "        {color={1,1,1,1},scale=1,proportional=false})\n"
        "end)\n";

    CHECK(sh_script_map_start(&mod, 1, src, 903, 0.0) == 1);
    h_p1 = sh_script_api_handle_of(&g_ents[0]);
    h_p2 = sh_script_api_handle_of(&g_ents[2]);
    CHECK(h_p1 != 0 && h_p2 != 0);

    /* 1. Player 2 deploys heavy_cannon while Player 1 holds stock shotgun:
     *    Player 1's stock HUD reticle MUST NOT be hidden by Player 2! */
    dctx.ply_h = h_p2; dctx.wep1 = "weapon/player/heavy_cannon"; dctx.wep2 = NULL;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_DEPLOY, push_test_deploy, NULL, &dctx);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0u);
    sh_script_tick(1.0, 0.016);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0u);

    /* 2. Player 2 fires at t=1.0s (0.6 heat), blocked by cooldown at t=1.2s, fires at t=1.6s (1.2 -> OVERHEATED!).
     *    Player 1 equips heavy_cannon at t=1.65s and MUST fire immediately with 0 heat and hide P1's stock reticle! */
    g_game_ms = 1000; sh_script_tick(1.0, 0.016);
    CHECK(sh_script_weapon_fire_check(h_p2, "weapon/player/heavy_cannon") == 0);
    g_game_ms = 1200; sh_script_tick(1.2, 0.016);
    CHECK(sh_script_weapon_fire_check(h_p2, "weapon/player/heavy_cannon") == 0); /* cooldown blocked for P2 */
    g_game_ms = 1600; sh_script_tick(1.6, 0.016);
    CHECK(sh_script_weapon_fire_check(h_p2, "weapon/player/heavy_cannon") == 0); /* P2 shot 2 -> overheated! */
    g_game_ms = 2200; sh_script_tick(2.2, 0.016);
    CHECK(sh_script_weapon_fire_check(h_p2, "weapon/player/heavy_cannon") == 0); /* P2 blocked by overheat */

    strcpy_s(g_ents[0].weapon, sizeof g_ents[0].weapon, "weapon/player/heavy_cannon");
    dctx.ply_h = h_p1; dctx.wep1 = "weapon/player/heavy_cannon"; dctx.wep2 = NULL;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_DEPLOY, push_test_deploy, NULL, &dctx);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0x08u); /* P1 deployed -> stock reticle hidden! */

    /* P2 holstering heavy_cannon for pistol MUST NOT unhide P1's stock reticle! */
    dctx.ply_h = h_p2; dctx.wep1 = "weapon/player/heavy_cannon"; dctx.wep2 = "weapon/player/pistol";
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_WEAPON_HOLSTER, push_test_holster, NULL, &dctx);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0x08u);

    /* Re-equip heavy_cannon on P2 and fire once on P1 at t=2.25s (must succeed despite P2 overheat/cooldown!). */
    dctx.ply_h = h_p2; dctx.wep1 = "weapon/player/heavy_cannon"; dctx.wep2 = NULL;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_WEAPON_DEPLOY, push_test_deploy, NULL, &dctx);
    g_game_ms = 2250; sh_script_tick(2.25, 0.016);
    CHECK(sh_script_weapon_fire_check(h_p1, "weapon/player/heavy_cannon") == 0);

    /* 3. Independent prev_swap_down & active_mod_idx:
     *    P1 presses and HOLDS RELOAD -> P1 swaps to precision_bolt while P2 stays on micro_missiles.
     *    While P1 is STILL holding RELOAD, P2 presses RELOAD -> P2 ALSO gets a clean rising edge! */
    g_game_ms = 3000; sh_script_tick(3.0, 0.016);
    btns = sh_script_player_button_bit("RELOAD");
    sh_script_player_dispatch_ucmd(h_p1, &fwd, &right, &up, &btns, &inh);
    sh_script_tick(3.02, 0.016);
    CHECK(find_hud_text("s1=1 s2=2 oh1=false oh2=true m1=precision_bolt m2=micro_missiles"));

    g_game_ms = 3100; sh_script_tick(3.1, 0.016);
    btns = sh_script_player_button_bit("RELOAD");
    sh_script_player_dispatch_ucmd(h_p1, &fwd, &right, &up, &btns, &inh); /* P1 still holding -> stays precision_bolt */
    btns = sh_script_player_button_bit("RELOAD");
    sh_script_player_dispatch_ucmd(h_p2, &fwd, &right, &up, &btns, &inh); /* P2 rising edge -> swaps to precision_bolt! */

    /* 4. Per-player water_volume isolation: P1 outside (x=200), P2 inside (0,0,0) */
    g_ents[0].pos[0] = 200.0f; g_ents[0].pos[1] = 0.0f; g_ents[0].pos[2] = 0.0f;
    g_ents[2].pos[0] = 0.0f;   g_ents[2].pos[1] = 0.0f; g_ents[2].pos[2] = 0.0f;
    mctx.ply_h = h_p1; sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_MOVE, push_test_move, NULL, &mctx);
    mctx.ply_h = h_p2; sh_script_hook_dispatch(SH_SCRIPT_HOOK_PLAYER_MOVE, push_test_move, NULL, &mctx);
    CHECK(g_ents[0].water_level == 0.0f && g_ents[2].water_level >= 0.45f);

    sh_script_tick(3.2, 0.016);
    CHECK(find_hud_text("m1=precision_bolt m2=precision_bolt w1=false w2=true"));

    /* 5. Per-player dodge isolation (before_damage cancels for dodging player only until P2 also dodges) */
    g_game_ms = 4000; sh_script_tick(4.0, 0.016);
    sh_script_queue_post(0, SH_SCRIPT_EV_INPUT, h_p1, h_p1, 0, 0.0f, "trigger_p1_dodge", NULL);
    sh_script_tick(4.02, 0.016);
    CHECK(sh_script_status("coop_sdk") == SH_SCRIPT_RUNNING);
    bctx.victim_h = h_p1; bctx.cancelled = 0;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_DAMAGE, push_test_bdmg, consume_test_bdmg, &bctx);
    CHECK(bctx.cancelled == 1);
    bctx.victim_h = h_p2; bctx.cancelled = 0;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_DAMAGE, push_test_bdmg, consume_test_bdmg, &bctx);
    CHECK(bctx.cancelled == 1);

    /* Advance past iframes (400ms) -> neither player cancels damage */
    g_game_ms = 4600; sh_script_tick(4.6, 0.016);
    bctx.victim_h = h_p1; bctx.cancelled = 0;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_DAMAGE, push_test_bdmg, consume_test_bdmg, &bctx);
    CHECK(bctx.cancelled == 0);

    /* P1 holsters heavy_cannon -> stock reticle unhidden! */
    dctx.ply_h = h_p1; dctx.wep1 = "weapon/player/heavy_cannon_pb"; dctx.wep2 = "weapon/player/shotgun";
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_WEAPON_HOLSTER, push_test_holster, NULL, &dctx);
    sh_script_hud_stock_masks(&mh, &ms, &sph, &sps);
    CHECK((mh & 0x08u) == 0u);

    sh_script_map_end();
    g_fake_local_ply = NULL;
    sh_script_api_set_net_input_mods(NULL, NULL, NULL, NULL);
}

static const void *g_select_guard_valid_decl_a;
static const void *g_select_guard_valid_decl_b;
static void *g_select_guard_valid_wep;
static void *g_select_guard_found_item;

static int test_select_guard_is_weapon_decl(const void *decl)
{
    if (!decl) return 0;
    if ((*((const uint8_t *)decl + SH_DECL_STATE_OFF) & SH_DECL_STATE_BAD_MASK) != 0u) return 0;
    return decl == g_select_guard_valid_decl_a || decl == g_select_guard_valid_decl_b;
}

static void *test_select_guard_cast_weapon(void *obj)
{
    return (obj && obj == g_select_guard_valid_wep) ? obj : NULL;
}

static int test_select_guard_is_weapon(void *obj)
{
    return (obj && obj == g_select_guard_valid_wep) ? 1 : 0;
}

static void *test_select_guard_find_item(void *inv, const void *decl)
{
    (void)inv;
    (void)decl;
    return g_select_guard_found_item;
}

static void test_pickup_and_select_by_decl_guard(void)
{
    uint8_t *pages = NULL;
    DWORD old_prot = 0;
    uint8_t fake_inv = 1;
    uint8_t valid_decl_a[0x500];
    uint8_t valid_decl_b[0x500];
    uint8_t bad_decl[0x330];
    uint8_t wep[0x1C08];
    uint8_t comp[0x130];

    memset(valid_decl_a, 0, sizeof valid_decl_a);
    memset(valid_decl_b, 0, sizeof valid_decl_b);
    memset(bad_decl, 0, sizeof bad_decl);
    memset(wep, 0, sizeof wep);
    memset(comp, 0, sizeof comp);

    g_select_guard_valid_decl_a = valid_decl_a;
    g_select_guard_valid_decl_b = valid_decl_b;
    g_select_guard_valid_wep = wep;

    /* 1. Decode relative CALL to idClass::Cast<idWeapon> at +0x16B. */
    {
        uint8_t stub[SH_WEAP_SELECT_DECL_CAST_OFF + 8];
        const uint8_t *target = NULL;
        int32_t rel = 0x5E8060;
        memset(stub, 0x90, sizeof stub);
        stub[SH_WEAP_SELECT_DECL_CAST_OFF] = 0xE8u;
        memcpy(stub + SH_WEAP_SELECT_DECL_CAST_OFF + 1, &rel, sizeof rel);
        CHECK(sh_weapon_decode_select_decl_cast(stub, &target) == 1);
        CHECK(target == stub + SH_WEAP_SELECT_DECL_CAST_OFF + 5 + rel);
        stub[SH_WEAP_SELECT_DECL_CAST_OFF] = 0x90u;
        CHECK(sh_weapon_decode_select_decl_cast(stub, &target) == 0);
        CHECK(sh_weapon_decode_select_decl_cast(NULL, &target) == 0);
    }

    /* 2. Pickup component validation: NULL component rejected, NULL primary allowed,
     *    loaded idDeclWeapon allowed, MakeDefault 0x330-byte idDeclInventory rejected
     *    without reading past 0x330 (verified with a hardware PAGE_NOACCESS guard page). */
    CHECK(sh_weapon_pickup_component_valid(NULL, test_select_guard_is_weapon_decl) == 0);
    *(const void **)(comp + SH_USEABLE_COMP_DECL_OFF) = NULL;
    CHECK(sh_weapon_pickup_component_valid(comp, test_select_guard_is_weapon_decl) == 1);
    *(const void **)(comp + SH_USEABLE_COMP_DECL_OFF) = valid_decl_a;
    CHECK(sh_weapon_pickup_component_valid(comp, test_select_guard_is_weapon_decl) == 1);
    /* State byte 0x34 (bit 2 = 0x04 MakeDefault in build 13954591) must be rejected even on valid_decl_a. */
    valid_decl_a[SH_DECL_STATE_OFF] = 0x34u;
    CHECK((valid_decl_a[SH_DECL_STATE_OFF] & SH_DECL_STATE_BAD_MASK) != 0u);
    CHECK(sh_weapon_pickup_component_valid(comp, test_select_guard_is_weapon_decl) == 0);
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 0);
    valid_decl_a[SH_DECL_STATE_OFF] = 0x30u; /* upper nibble flags with low 3 bits clear = valid parsed decl */
    CHECK((valid_decl_a[SH_DECL_STATE_OFF] & SH_DECL_STATE_BAD_MASK) == 0u);
    CHECK(sh_weapon_pickup_component_valid(comp, test_select_guard_is_weapon_decl) == 1);
    valid_decl_a[SH_DECL_STATE_OFF] = 0u;
    *(const void **)(comp + SH_USEABLE_COMP_DECL_OFF) = bad_decl;
    CHECK(sh_weapon_pickup_component_valid(comp, test_select_guard_is_weapon_decl) == 0);

    pages = (uint8_t *)VirtualAlloc(NULL, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    CHECK(pages != NULL);
    if (pages) {
        uint8_t *guarded_decl = pages + 4096 - 0x330;
        uint8_t *guarded_item = pages + 4096 - 0x1F8;
        CHECK(VirtualProtect(pages + 4096, 4096, PAGE_NOACCESS, &old_prot) != 0);

        /* MakeDefault 0x330-byte idDeclInventory abutting PAGE_NOACCESS. */
        memset(guarded_decl, 0, 0x330);
        *(const void **)(comp + SH_USEABLE_COMP_DECL_OFF) = guarded_decl;
        CHECK(sh_weapon_pickup_component_valid(comp, test_select_guard_is_weapon_decl) == 0);

        /* 3. Base 0x1F8-byte idInventoryItem abutting PAGE_NOACCESS:
         *    must be rejected before reading +0x8D4 or +0x1898! */
        memset(guarded_item, 0, 0x1F8);
        *(const void **)(guarded_item + 0x30u) = valid_decl_a;
        g_select_guard_found_item = guarded_item;
        CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                               test_select_guard_is_weapon_decl,
                                               test_select_guard_cast_weapon,
                                               test_select_guard_is_weapon) == 0);
        /* Even when cast_weapon is NULL, is_weapon rejects the 0x1F8-byte item without OOB reads. */
        CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                               test_select_guard_is_weapon_decl,
                                               NULL, test_select_guard_is_weapon) == 0);

        VirtualFree(pages, 0, MEM_RELEASE);
    }

    /* 4. Unowned valid weapon decl passes through (returns 1) so native missing-item path runs. */
    g_select_guard_found_item = NULL;
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 1);

    /* 5. Non-weapon or NULL decl rejected immediately. */
    CHECK(sh_weapon_prepare_select_by_decl(NULL, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 0);
    CHECK(sh_weapon_prepare_select_by_decl(bad_decl, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 0);

    /* 6. Valid idWeapon with corrupted/out-of-range fireMode (+0x8D4 = -1 or 999999) clamps to 0. */
    *(const void **)(wep + 0x30u) = valid_decl_a;
    *(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) = 777777;
    g_select_guard_found_item = wep;
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 1);
    CHECK(*(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) == 0);

    *(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) = -1;
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 1);
    CHECK(*(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) == 0);

    /* 7. fireMode == 1 with NULL secondaryFireDecl (+0x480) and NULL weaponData[1].weaponDecl
     *    falls back cleanly to fireMode 0 instead of returning NULL from GetWeaponDeclForMode. */
    *(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) = 1;
    *(const void **)(valid_decl_a + 0x480u) = NULL;
    *(const void **)(wep + 0x1898u + 400u) = NULL;
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 1);
    CHECK(*(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) == 0);

    /* 8. fireMode == 1 with valid secondaryFireDecl (+0x480 = valid_decl_b) stays in fireMode 1. */
    *(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) = 1;
    *(const void **)(valid_decl_a + 0x480u) = valid_decl_b;
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 1);
    CHECK(*(int *)(wep + SH_WEAPON_FIRE_MODE_OFF) == 1);

    /* 9. Corrupted base_decl (+0x30 = bad_decl) on an idWeapon is rejected. */
    *(const void **)(wep + 0x30u) = bad_decl;
    CHECK(sh_weapon_prepare_select_by_decl(valid_decl_a, &fake_inv, test_select_guard_find_item,
                                           test_select_guard_is_weapon_decl,
                                           test_select_guard_cast_weapon,
                                           test_select_guard_is_weapon) == 0);
}

int main(void)
{
    sh_script_engine eng = {0};
    sh_script_weapon_engine weng = {0};
    sh_script_combat_engine ceng = {0};
    sh_script_source src = { NULL, src_list, src_read, src_rel };

    {
        char weapon[SH_WEAP_TRACER_MANAGER_OFF + 1];
        char remote, model, world, local, other_view;
        const void *manager = weapon + SH_WEAP_TRACER_MANAGER_OFF;
        const void *previous;
        CHECK(sh_weapon_first_person_tracer_owner(manager, weapon, &local, &local));
        CHECK(!sh_weapon_first_person_tracer_owner(&remote, weapon, &local, &local));
        CHECK(!sh_weapon_first_person_tracer_owner(manager, weapon, &local, NULL));
        CHECK(!sh_weapon_first_person_tracer_owner(manager, weapon, &local, &other_view));
        CHECK(!sh_weapon_first_person_tracer_owner(manager, NULL, NULL, NULL));
        CHECK(sh_weapon_submit_tracer_model(&model));
        previous = sh_weapon_tracer_scope(&model);
        CHECK(!sh_weapon_submit_tracer_model(&model) && sh_weapon_submit_tracer_model(&world));
        CHECK(sh_weapon_tracer_scope(NULL) == &model);
        CHECK(sh_weapon_submit_tracer_model(&model));
        sh_weapon_tracer_scope(&model);
        CHECK(!sh_weapon_submit_tracer_model(&model));
        sh_weapon_tracer_scope(previous);
        CHECK(sh_weapon_submit_tracer_model(&model));
    }

    {
        sh_weapon_spread_curve kick = { 103, 240, 1.0f / 240, 1.56f, 0, 105, 1.54f };
        const float crouched = sh_weapon_spread_value(3.31f, 1.75f, 1.56f, 1.75f, 3, 2.75f);
        CHECK(sizeof(kick) == 28);
        sh_weapon_spread_return(&kick, 3, 240);
        CHECK(kick.duration == 125 && kick.sample == 102 && fabsf(kick.inverse * 125 - 1) < 0.0001f);
        kick.from = 3;
        sh_weapon_spread_return(&kick, 3, 240);
        CHECK(kick.duration == 240);
        kick.to = 3;
        sh_weapon_spread_return(&kick, 3, 90);
        CHECK(kick.duration == 240);
        CHECK(fabsf(crouched - 3.18f) < 0.0001f);
        CHECK(fabsf(sh_weapon_spread_value(14, 4, 3, 1.75f, 3, 2.75f) - 9) < 0.0001f);
        CHECK(fabsf(sh_weapon_spread_value(7, 4, 3, 2, 3, 3) - 5) < 0.0001f);
        CHECK(sh_weapon_spread_value(0, 2, 1, 2, 3, 3) == 0);
    }

    {
        const float threshold = 11.0f / 190.0f;
        float value = sh_weapon_motion_step(0, 96, 240, 4, threshold, 0.5f, 1, 1, 0, 0, .52f);
        CHECK(fabsf(value - .2f) < 1e-6f);
        CHECK(fabsf(2 + 3 * value - 2.6f) < 1e-6f);
        value = sh_weapon_motion_step(value, 144, 240, 4, threshold, .5f, 1, 1, 0, 0, .52f);
        CHECK(fabsf(value - .5f) < 1e-6f);
        CHECK(sh_weapon_motion_step(value, 240, 240, 4, threshold, .5f, 1, 1, 0, 0, .52f) == 1);
        CHECK(fabsf(sh_weapon_motion_step(1, 96, 240, 4, threshold, .5f, 0, 1, 0, 0, .52f) - .6f) < 1e-6f);
        CHECK(sh_weapon_motion_step(.6f, 144, 240, 4, threshold, 0, 0, 1, 0, 0, .52f) == 0);
        CHECK(fabsf(sh_weapon_motion_step(.2f, 48, 240, 4, threshold, .5f, 1, 1, 0, 1, .52f) - .82f) < 1e-6f);
        CHECK(sh_weapon_motion_step(.8f, 48, 240, 4, threshold, .5f, 1, 1, 0, 1, .52f) == 1);
        CHECK(sh_weapon_motion_step(0, 96, 240, 4, threshold, threshold, 1, 1, 0, 0, .52f) == 0);
        CHECK(sh_weapon_motion_step(0, 96, 240, 4, threshold, .5f, 1, 0, 0, 0, .52f) == 0);
        CHECK(sh_weapon_motion_step(.2f, 96, 240, 4, threshold, .5f, 1, 1, 1, 1, .52f) == 0);
    }

    /* Pure enum parser checks */
    CHECK(sh_hands_parse_action("reload") == 6);
    CHECK(sh_hands_parse_action("HANDSACTION_MELEE") == 7);
    CHECK(sh_hands_parse_action("mod_swap") == 11);
    CHECK(sh_hands_parse_action("charge") == 39);
    CHECK(sh_hands_parse_action("bogus") == -1);
    CHECK(strcmp(sh_hands_action_name(11), "bringup") == 0);
    CHECK(strcmp(sh_hands_state_name(0), "idle") == 0);
    CHECK(strcmp(sh_hands_state_name(18), "transitioning") == 0);
    CHECK(strcmp(sh_hands_state_name(-1), "none") == 0);

    eng.resolve = f_resolve;
    eng.spawn_id = f_spawn_id;
    eng.kind = f_kind;
    eng.is_class = f_is_class;
    eng.class_name = f_class_name;
    eng.slots = f_slots;
    eng.slot_spawn_id = f_slot_sid;
    eng.origin = f_origin;
    eng.game_time_ms = f_game_time_ms;
    eng.trace = f_trace;
    eng.event = f_event;
    eng.local_player = f_local_player;

    {
        static sh_script_player_engine peng = {0};
        peng.add_impulse = p_add_imp_w;
        peng.get_water_level = p_get_water_w;
        peng.set_water_level = p_set_water_w;
        peng.get_view_angles = p_get_ang_w;
        peng.is_on_ground = p_on_ground_w;
        peng.is_crouching = p_crouch_w;
        peng.set_view_kick = p_set_kick_w;
        peng.get_view_kick = p_get_kick_w;
        peng.key_down = p_key_down;
        sh_script_player_set_engine(&peng);
    }

    weng.active_weapon = w_active;
    weng.give_weapon = w_give;
    weng.select_weapon = w_select;
    weng.hands_play_action = w_hands_play;
    weng.hands_clear_action = w_hands_clear;
    weng.hands_state = w_hands_state;
    weng.weapon_set_submesh = w_set_submesh;
    weng.weapon_ammo = w_ammo;
    weng.weapon_magazine = w_magazine;
    weng.set_weapon_ammo = w_set_ammo;
    weng.swap_weapon_variant = w_swap_variant;
    weng.weapon_muzzle_pos = w_muzzle;
    weng.weapon_state = w_weapon_state;
    weng.remove_weapon = w_remove_weapon;
    weng.has_weapon = w_has_weapon;
    weng.weapons = w_weapons;
    weng.set_weapon_ammo_for = w_set_ammo_for;
    weng.has_perk = w_has_perk;
    weng.perk_active = w_perk_active;
    weng.weapon_spin_impulse = w_weapon_spin_impulse;

    ceng.decl = c_decl;
    ceng.actor_damage_ex = c_actor_damage_ex;
    ceng.emp_stun = c_emp_stun;

    sh_script_api_set_engine(&eng);
    sh_script_handles_set_resolver(f_resolve);
    sh_script_weapon_set_engine(&weng);
    sh_script_combat_set_engine(&ceng);

    sh_script_api_register();
    ph_register_math();
    sh_script_net_register();
    sh_script_player_register();
    sh_script_weapon_register();
    sh_script_hud_register();
    sh_script_combat_register();

    {
        sh_cook_model m[3] = {{0}, {0}, {0}};
        m[0].index = 0; m[0].equation = "anim0";
        m[1].index = 1; m[1].equation = "anim0 * grenadeCookScale"; m[1].num_aliases = 1;
        m[2].index = 2; m[2].equation = "anim0";
        CHECK(sizeof *m == 64);
        CHECK(sh_weapon_cook_model(m, 3, 2) == 2);
        CHECK(sh_weapon_cook_model(m, 2, 2) == 1);
        CHECK(sh_weapon_cook_model(m, 1, 2) == -1);
        m[0].equation = "anim0 * grenadeCookScaleTail";
        CHECK(sh_weapon_cook_model(m, 1, 2) == -1);
        m[1].num_aliases = 2;
        CHECK(sh_weapon_cook_model(m, 2, 2) == -2);
        m[1].num_aliases = 1;
        m[0].equation = "anim0 * grenadeCookScale"; m[0].num_aliases = 1;
        CHECK(sh_weapon_cook_model(m, 2, 2) == -2);
        CHECK(sh_weapon_cook_model(NULL, 1, 2) == -2);
    }
    test_native_magazine_acquisition();
    test_private_ammo_pickup();
    test_native_magazine_reload();
    test_weapon_wheel_and_clip_max();
    run_c_api_tests(&src);
    run_held_state_test(&src);
    {
        uint8_t flags[7] = {0};
        flags[3] = 0x10;
        CHECK(sh_weapon_loop_zoom_allowed(flags, 8, "shootstate", "mods/example/weapon", 1, 1, ""));
        CHECK(sh_weapon_loop_zoom_allowed(flags, 18, "shootstate_into", "mods/example/weapon", 1, 1, ""));
        CHECK(sh_weapon_loop_zoom_allowed(flags, 0, "shootstate_recovery", "mods/example/weapon", 1, 1, ""));
        CHECK(!sh_weapon_loop_zoom_allowed(flags, 8, "shootstate", "stock/weapon", 1, 1, ""));
        CHECK(!sh_weapon_loop_zoom_allowed(flags, 8, "shootstate", "mods/example/weapon", 1, 0, ""));
        CHECK(!sh_weapon_loop_zoom_allowed(flags, 8, "shootstate", "mods/example/weapon", 1, 1, "other"));
        CHECK(!sh_weapon_loop_zoom_allowed(flags, 8, "melee", "mods/example/weapon", 1, 1, ""));
        flags[3] |= 1;
        CHECK(!sh_weapon_loop_zoom_allowed(flags, 8, "shootstate", "mods/example/weapon", 1, 1, ""));
    }
    run_zoom_timing_tests();
    run_lua_kit_tests(&src);
    run_seams_tests(&src);
    run_inventory_perk_swap_hud_tests(&src);
    run_zero_ammo_and_dead_swap_tests(&src);
    run_intro_override_and_give_opts_tests(&src);
    run_weapon_props_and_spin_tests(&src);
    test_level_stats_growth_and_emp_stun(&src);
    test_coop_cmd_key_held_and_client_1p_apis(&src);
    test_coop_two_player_weapon_and_player_sdk_isolation(&src);
    test_pickup_and_select_by_decl_guard();

    if (g_fail) return 1;
    printf("script_weapon_hands_test: ok\n");
    return 0;
}
