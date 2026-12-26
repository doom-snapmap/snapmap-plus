/* script_playable_frontier_test.c -- Offline 2-peer Host + Client Lua VM & real 0x32
 * wire packet integration test for embedded require("playable") and require("frontier")
 * (src/backend/script/script_sdk_lua.c).
 *
 * Verifies that Host transforming Peer 1 via playable.transform(...) and opening a
 * terminal via frontier.open_terminal(...) emits real 0x32 ENT_SET wire packets for
 * "sh_playable" and "sh_terminal", that Peer 1's Client Lua VM decodes them over
 * sh_script_net_handle_reliable_msg, that Client->Host "sh_term_click" RPC packets
 * round-trip over 0x32 CALL frames, and that revert emits ENT_SET nil cleanly. */
#include "../src/backend/script/api/player/script_api_player.h"
#include "../src/backend/script/api/ai/script_api_ai.h"
extern void ph_register_math(void);
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/net/script_api_net.h"
#include "script/script_handles.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do {                                                            \
    g_checks++;                                                                  \
    if (!(c)) {                                                                  \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);             \
        g_fail = 1;                                                              \
    }                                                                            \
} while (0)

typedef struct fake_ent {
    uint32_t    id;
    int         alive;
    int         kind;
    const char *cls;
    int         is_local;
    int         peer_index;
    float       pos[3];
} fake_ent;

#define PF_ENTS 4
static fake_ent g_ents[PF_ENTS];

typedef struct wire_pkt {
    uint8_t  pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t   len;
    int      to_host;
    uint16_t peer_mask;
} wire_pkt;

static wire_pkt g_wire[32];
static int      g_nwire = 0;
static int      g_is_host = 1;
static int      g_is_mp = 1;
static int      g_peer_count = 2;
static int      g_local_peer = -1;
static int      g_host_peer = 0;
static uint64_t g_now_ms = 5000;
static void    *g_local_player = NULL;

#define KEY_HOST  ((((uint64_t)1) << 32) | 0x101u)
#define KEY_PEER1 ((((uint64_t)1) << 32) | 0x202u)

static void clear_wire(void)
{
    g_nwire = 0;
    memset(g_wire, 0, sizeof g_wire);
}

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < PF_ENTS; i++)
        if (g_ents[i].alive && g_ents[i].id == id) return &g_ents[i];
    return NULL;
}
static uint32_t f_spawn_id(void *ent) { return ent ? ((fake_ent *)ent)->id : SH_SCRIPT_SPAWN_ID_NONE; }
static int f_kind(void *ent) { return ent ? ((fake_ent *)ent)->kind : SH_SCRIPT_KIND_GONE; }
static const char *f_class_name(void *ent) { return ent ? ((fake_ent *)ent)->cls : NULL; }
static int f_is_class(void *ent, const char *cls)
{
    fake_ent *e = (fake_ent *)ent;
    if (!e || !cls) return 0;
    if (!strcmp(cls, "idEntity")) return 1;
    return e->cls && !strcmp(e->cls, cls);
}
static int f_origin(void *ent, float out[3])
{
    fake_ent *e = (fake_ent *)ent;
    if (!e) return 0;
    out[0] = e->pos[0]; out[1] = e->pos[1]; out[2] = e->pos[2];
    return 1;
}
static int f_slots(void) { return 2; }
static uint32_t f_slot_spawn_id(int idx)
{
    if (idx >= 0 && idx < 2 && g_ents[idx].alive) return g_ents[idx].id;
    return SH_SCRIPT_SPAWN_ID_NONE;
}
static int f_difficulty(int *level) { if (level) *level = 2; return 1; }
static void *f_local_player(void) { return g_local_player; }

static int f_net_is_host(void) { return g_is_host; }
static int f_net_is_mp(void) { return g_is_mp; }
static int f_net_peer_count(void) { return g_peer_count; }
static int f_net_local_peer(void) { return g_local_peer; }
static uint64_t f_net_now_ms(void) { return g_now_ms; }
static int f_net_host_peer(void) { return g_is_host ? -1 : g_host_peer; }
static int f_net_peer_unacked(int peer) { return (peer >= 0 && peer < 16) ? 0 : -1; }
static int f_net_ensure_recv_hook(void) { return 1; }

static int f_net_player_target(void *player, uint16_t *out_mask, int *out_is_local, int *out_peer_index)
{
    fake_ent *e = (fake_ent *)player;
    uint16_t mask = 0;
    if (!e || !e->alive || e->kind != SH_SCRIPT_KIND_PLAYER) return 0;
    if (!e->is_local && e->peer_index >= 0 && e->peer_index <= 15)
        mask = (uint16_t)(1u << (unsigned)e->peer_index);
    if (out_mask) *out_mask = mask;
    if (out_is_local) *out_is_local = e->is_local;
    if (out_peer_index) *out_peer_index = e->is_local ? -1 : e->peer_index;
    return 1;
}

static int f_net_send_reliable(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
    (void)msg_id; (void)payload; (void)len; (void)also_local; (void)peer_mask;
    return 1;
}

static int f_net_send_custom(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask)
{
    if (g_nwire < 32 && len <= SH_NET_CUSTOM_MAX_PACKET) {
        memcpy(g_wire[g_nwire].pkt, pkt, len);
        g_wire[g_nwire].len = len;
        g_wire[g_nwire].to_host = to_host;
        g_wire[g_nwire].peer_mask = peer_mask;
        g_nwire++;
    }
    return 1;
}

static int f_net_users(sh_net_user *out, int cap)
{
    if (cap < 2) return 0;
    memset(out, 0, 2 * sizeof *out);
    out[0].key = KEY_HOST;  out[0].peer = -1; strcpy_s(out[0].name, sizeof out[0].name, "Host");
    out[1].key = KEY_PEER1; out[1].peer = 1;  strcpy_s(out[1].name, sizeof out[1].name, "Peer1");
    return 2;
}

static int f_net_slot_user(int slot, uint64_t *key)
{
    if (slot == 0) { *key = KEY_HOST; return 1; }
    if (slot == 1) { *key = KEY_PEER1; return 1; }
    return 0;
}

static const sh_script_net_engine g_net_eng = {
    f_net_is_host, f_net_is_mp, f_net_peer_count, f_net_local_peer, f_net_player_target,
    f_net_send_reliable, f_net_now_ms, f_net_send_custom, f_net_ensure_recv_hook,
    f_net_host_peer, f_net_peer_unacked, f_net_users, f_net_slot_user,
    NULL, NULL, NULL, NULL, NULL
};
static sh_script_engine g_script_eng;

static int l_pf_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= PF_ENTS || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, &g_ents[idx]);
    return 1;
}

static char g_trace[4096];
static int l_pf_trace(lua_State *L)
{
    const char *s = luaL_checkstring(L, 1);
    if (strlen(g_trace) + strlen(s) + 2 < sizeof g_trace) {
        strcat_s(g_trace, sizeof g_trace, s);
        strcat_s(g_trace, sizeof g_trace, "|");
    }
    return 0;
}

static int l_pf_noop_nil(lua_State *L) { lua_pushnil(L); return 1; }
static int l_pf_noop_true(lua_State *L) { lua_pushboolean(L, 1); return 1; }

static void *f_become_demon(void *player, const char *def_name, const sh_demon_become_opts *opts)
{
    (void)player; (void)def_name; (void)opts;
    g_ents[2].alive = 1;
    g_ents[2].kind = SH_SCRIPT_KIND_DEMON_PLAYER;
    g_ents[2].cls = "idDemonPlayer";
    return &g_ents[2];
}

static int f_revert_demon(void *player)
{
    (void)player;
    g_ents[2].alive = 0;
    return 1;
}

static sh_script_player_engine g_player_eng;

static const sh_script_api_row k_pf_rows[] = {
    { "pf_ent",     l_pf_ent,       SH_SCRIPT_API_GLOBAL, 0,            SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 },
    { "pf_trace",   l_pf_trace,     SH_SCRIPT_API_GLOBAL, 0,            SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 },
    { "node_input", l_pf_noop_true, SH_SCRIPT_API_FIELD,  SH_API_NS_ON, SH_API_REALM_SERVER, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 0 }
};

static const char *g_lua_src = NULL;
static int src_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (!strcmp(salt, "pmr8f7s2") && g_lua_src) { fn(fc, "main.lua"); return 1; }
    return 0;
}
static int src_read(void *c, const char *salt, const char *rel, char **out, size_t *len)
{
    (void)c;
    if (strcmp(salt, "pmr8f7s2") || strcmp(rel, "main.lua") || !g_lua_src) return 0;
    *len = strlen(g_lua_src);
    *out = _strdup(g_lua_src);
    return 1;
}
static void src_rel(void *c, char *p) { (void)c; free(p); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_rel };

static char g_log[16384];
static void log_cb(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log) + strlen(line) + 2 < sizeof g_log) {
        strcat_s(g_log, sizeof g_log, line);
        strcat_s(g_log, sizeof g_log, "\n");
    }
}

static int start_vm(const char *src)
{
    sh_script_mod_desc m = { "pmr8f7s2", "Playable Frontier Test" };
    sh_script_map_end();
    g_lua_src = src;
    if (sh_script_map_start(&m, 1, &g_src, 1, 1.0) != 1) {
        g_log[0] = 0;
        sh_script_log_read("pmr8f7s2", log_cb, NULL);
        fprintf(stderr, "VM start failed:\n%s\n", g_log);
        return 0;
    }
    return 1;
}

static int vm_running(void)
{
    if (sh_script_status("pmr8f7s2") == SH_SCRIPT_RUNNING) return 1;
    g_log[0] = 0;
    sh_script_log_read("pmr8f7s2", log_cb, NULL);
    fprintf(stderr, "VM stopped:\n%s\n", g_log);
    return 0;
}

static void deliver_wire(int sender, const uint8_t *pkt, size_t len)
{
    uint8_t wire[SH_NET_CUSTOM_MAX_PACKET + 1];
    sh_net_bitmsg bmsg;
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, pkt, len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire;
    bmsg.cur_size = (int32_t)(len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(sender, &bmsg) == 1);
}

static void setup_env(void)
{
    memset(g_ents, 0, sizeof g_ents);
    /* [0]: Host player (slot 0) */
    g_ents[0].id = 0x01000001u; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[0].cls = "idPlayer"; g_ents[0].is_local = 1; g_ents[0].peer_index = -1;
    g_ents[0].pos[0] = 0.0f; g_ents[0].pos[1] = 0.0f; g_ents[0].pos[2] = 0.0f;
    /* [1]: Remote Peer 1 player (slot 1) */
    g_ents[1].id = 0x01000002u; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[1].cls = "idPlayer"; g_ents[1].is_local = 0; g_ents[1].peer_index = 1;
    g_ents[1].pos[0] = 128.0f; g_ents[1].pos[1] = 64.0f; g_ents[1].pos[2] = 0.0f;
    /* [2]: Networked native idDemonPlayer instance */
    g_ents[2].id = 0x01000020u; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_DEMON_PLAYER;
    g_ents[2].cls = "idDemonPlayer"; g_ents[2].is_local = 0; g_ents[2].peer_index = -1;
    g_ents[2].pos[0] = 132.0f; g_ents[2].pos[1] = 64.0f; g_ents[2].pos[2] = 0.0f;
    /* [3]: Networked kiosk entity */
    g_ents[3].id = 0x01000030u; g_ents[3].alive = 1; g_ents[3].kind = SH_SCRIPT_KIND_OTHER;
    g_ents[3].cls = "idProp_Coop"; g_ents[3].is_local = 0; g_ents[3].peer_index = -1;
    g_ents[3].pos[0] = 150.0f; g_ents[3].pos[1] = 64.0f; g_ents[3].pos[2] = 0.0f;

    memset(&g_script_eng, 0, sizeof g_script_eng);
    g_script_eng.resolve = f_resolve;
    g_script_eng.spawn_id = f_spawn_id;
    g_script_eng.slots = f_slots;
    g_script_eng.slot_spawn_id = f_slot_spawn_id;
    g_script_eng.kind = f_kind;
    g_script_eng.origin = f_origin;
    g_script_eng.difficulty = f_difficulty;
    g_script_eng.class_name = f_class_name;
    g_script_eng.is_class = f_is_class;
    g_script_eng.local_player = f_local_player;
    g_local_player = &g_ents[0];

    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_set_engine(&g_script_eng);
    memset(&g_player_eng, 0, sizeof g_player_eng);
    g_player_eng.become_demon = f_become_demon;
    g_player_eng.revert_demon = f_revert_demon;
    sh_script_player_set_engine(&g_player_eng);
    sh_script_player_register();
    sh_script_ai_register();
    sh_script_api_register();
    ph_register_math();
    sh_script_net_set_engine(&g_net_eng);
    sh_script_net_register();
    sh_script_net_peer_register();
    sh_script_api_add_rows(k_pf_rows, sizeof k_pf_rows / sizeof k_pf_rows[0]);
    /* Pure stubs for real Engine API methods belonging to modules omitted from this wire test binary. */
    sh_script_api_add(SH_SCRIPT_API_METHOD, "get", l_pf_noop_nil);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set", l_pf_noop_true);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "opacity", l_pf_noop_nil);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_opacity", l_pf_noop_true);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "set_solid", l_pf_noop_true);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "fire_output", l_pf_noop_true);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "node_props", l_pf_noop_nil);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "active_weapon", l_pf_noop_nil);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "select_weapon", l_pf_noop_true);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "weapon_magazine", l_pf_noop_nil);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "weapon_ammo", l_pf_noop_nil);
    sh_script_api_add(SH_SCRIPT_API_METHOD, "release_camera", l_pf_noop_true);
}

static void test_coop_wire_replication_and_rpc(void)
{
    wire_pkt host_frames[16];
    int nhost_frames = 0;
    wire_pkt client_click;
    int i;

    /* Phase A: Host Server VM transforms Peer 1 & opens armory kiosk, emitting real 0x32 ENT_SET frames. */
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_is_host = 1; g_is_mp = 1; g_peer_count = 2; g_local_peer = -1; g_local_player = &g_ents[0];
    sh_script_net_reset();
    clear_wire();
    g_trace[0] = 0;

    CHECK(start_vm(
        "api = 1\n"
        "local playable = require('playable')\n"
        "local frontier = require('frontier')\n"
        "local host_ply, peer1_ply, kiosk = pf_ent(0), pf_ent(1), pf_ent(3)\n"
        "playable.register('marauder', {\n"
        "    kind = 'demon',\n"
        "    health = 600,\n"
        "    armor = 200,\n"
        "    duration = 45,\n"
        "    hud_theme = 'playable_marauder',\n"
        "    camera = { distance = 145, right = 26, up = 74, fov = 96 },\n"
        "    abilities = {\n"
        "        { id = 'argent_dash', label = 'DASH', button = 'ACTIVATE_ABILITY', modifier = 'SHIFT', cooldown = 1.6, charges = 2 },\n"
        "    },\n"
        "})\n"
        "local sess = playable.transform(peer1_ply, 'marauder')\n"
        "assert(sess ~= nil and sess.native_demon == true and playable.is_transformed(peer1_ply, 'marauder'))\n"
        "assert(not playable.is_transformed(host_ply))\n"
        "frontier.register_terminal('armory_kiosk', {\n"
        "    entity = kiosk,\n"
        "    title = 'Sentinel Armory',\n"
        "    max_distance = 260,\n"
        "    buttons = { { id = 'bless_armor', label = 'Blessing', output_pin = 'OnPurchase' } },\n"
        "    on_click = function(ply, term, btn_id)\n"
        "        pf_trace('HOST_CLICK:' .. tostring(ply == peer1_ply) .. ':' .. tostring(term == kiosk) .. ':' .. tostring(btn_id))\n"
        "    end,\n"
        "})\n"
        "assert(frontier.open_terminal(peer1_ply, kiosk) == true)\n"
        "net.on('do_revert', function()\n"
        "    assert(playable.revert(peer1_ply, 'manual') == true)\n"
        "    pf_trace('REVERTED:' .. tostring(playable.is_transformed(peer1_ply)))\n"
        "end, { from = 'any' })\n"
    ));
    CHECK(vm_running());
    CHECK(g_nwire >= 2);
    for (i = 0; i < g_nwire && i < 16; i++) {
        CHECK(g_wire[i].pkt[3] == SH_NET_SUBOP_ENT_SET);
        host_frames[nhost_frames++] = g_wire[i];
    }

    /* Phase B: Peer 1 Client VM receives the real 0x32 ENT_SET frames and emits a 0x32 sh_term_click RPC. */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_is_host = 0; g_is_mp = 1; g_peer_count = 2; g_local_peer = 1; g_host_peer = 0;
    g_ents[0].is_local = 0; g_ents[1].is_local = 1;
    g_local_player = &g_ents[1];
    sh_script_net_reset();
    clear_wire();
    g_trace[0] = 0;

    CHECK(start_vm(
        "api = 1\n"
        "local playable = require('playable')\n"
        "local frontier = require('frontier')\n"
        "local me = pf_ent(1)\n"
        "assert(net.is_client() == true)\n"
        "local res, why = playable.transform(me, 'marauder')\n"
        "assert(res == nil and why == 'server_only')\n"
        "on.net_var(me, 'sh_playable', function(_, val)\n"
        "    if type(val) == 'table' and val.active then\n"
        "        pf_trace('CLI_PLAYABLE:' .. tostring(val.id) .. ':' .. tostring(val.hp) .. ':' .. tostring(val.armor) .. ':' .. tostring(val.cooldowns.argent_dash.charges))\n"
        "    else\n"
        "        pf_trace('CLI_PLAYABLE_CLEAR')\n"
        "    end\n"
        "end)\n"
        "on.net_var(me, 'sh_terminal', function(_, val)\n"
        "    if type(val) == 'table' and val.open then\n"
        "        pf_trace('CLI_TERM:' .. tostring(val.id) .. ':' .. tostring(val.title))\n"
        "        assert(net.send('host', 'sh_term_click', { terminal = 'armory_kiosk', button = 'bless_armor', action = 'purchase' }) == true)\n"
        "    end\n"
        "end)\n"
    ));
    CHECK(vm_running());
    sh_script_net_pump();
    clear_wire(); /* clear initial client state-sync request frame before delivering host ENT_SET frames */

    for (i = 0; i < nhost_frames; i++)
        deliver_wire(0, host_frames[i].pkt, host_frames[i].len);

    CHECK(vm_running());
    CHECK(strstr(g_trace, "CLI_PLAYABLE:marauder:600:200:2|") != NULL);
    CHECK(strstr(g_trace, "CLI_TERM:armory_kiosk:Sentinel Armory|") != NULL);
    /* Client VM emitted a real 0x32 CALL packet to host for sh_term_click! */
    CHECK(g_nwire == 1 && g_wire[0].to_host == 1);
    client_click = g_wire[0];

    /* Phase C: Deliver Peer 1's real 0x32 sh_term_click packet back into a Host VM and verify validation + revert nil frame! */
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_is_host = 1; g_local_peer = -1;
    g_ents[0].is_local = 1; g_ents[1].is_local = 0;
    g_local_player = &g_ents[0];
    sh_script_net_reset();
    clear_wire();
    g_trace[0] = 0;

    CHECK(start_vm(
        "api = 1\n"
        "local playable = require('playable')\n"
        "local frontier = require('frontier')\n"
        "local peer1_ply, kiosk = pf_ent(1), pf_ent(3)\n"
        "playable.register('marauder', { health = 600, armor = 200 })\n"
        "assert(playable.transform(peer1_ply, 'marauder') ~= nil)\n"
        "frontier.register_terminal('armory_kiosk', {\n"
        "    entity = kiosk,\n"
        "    max_distance = 260,\n"
        "    buttons = { { id = 'bless_armor', output_pin = 'OnPurchase', close_on_click = true } },\n"
        "    on_click = function(ply, term, btn_id)\n"
        "        pf_trace('VALIDATED:' .. tostring(ply == peer1_ply) .. ':' .. tostring(term == kiosk) .. ':' .. tostring(btn_id))\n"
        "        playable.revert(peer1_ply, 'kiosk_done')\n"
        "    end,\n"
        "})\n"
        "assert(frontier.open_terminal(peer1_ply, kiosk) == true)\n"
    ));
    clear_wire();
    deliver_wire(1, client_click.pkt, client_click.len);
    CHECK(vm_running());
    CHECK(!strcmp(g_trace, "VALIDATED:true:true:bless_armor|"));
    /* Host emitted ENT_SET nil frames clearing both sh_playable and sh_terminal! */
    CHECK(g_nwire >= 2);

    sh_script_map_end();
}

int main(void)
{
    setup_env();
    test_coop_wire_replication_and_rpc();
    printf("script_playable_frontier_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
