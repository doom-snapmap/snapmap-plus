/* script_api_net_peer_test.c -- offline pure-C + Lua VM tests of the net module's peer part (script_api_net_peer.c):
 * the session's people as peer handles (net.peers, net.peer: l_net_peers, l_net_peer) and their calls (peer:player,
 * peer:name, peer:is_host, peer:index, with exists from the runtime), the player slots (net.slot_player,
 * player:slot: l_net_slot_player, l_player_slot), the peer numbering every machine shares (net.local_peer,
 * net.player_peer and the sender a net.on handler gets, on the host and on a client), peer handles as targets, and
 * the stale rule: a person who leaves is gone from their handle, and one who comes back is a new presence. */
#include "../src/backend/script/api/player/script_api_player.h"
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

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

/* ---- the session: three people, each with a player in a slot ---- */

typedef struct fake_ent {
    uint32_t    id;
    int         alive;
    int         kind;
    const char *cls;
} fake_ent;

/* [0] the host's player (slot 0), [1] Alice's (slot 1), [2] Bob's (slot 2), [3] a networked prop. */
#define PEER_TEST_ENTS 4
static fake_ent g_ents[PEER_TEST_ENTS];

/* lobbyUserIDs: the u32 at user +0x14 and the byte at +0x18. */
#define KEY_HOST  ((((uint64_t)1) << 32) | 0x101u)
#define KEY_ALICE ((((uint64_t)1) << 32) | 0x202u)
#define KEY_BOB   ((((uint64_t)2) << 32) | 0x303u)
#define WHO_HOST  1
#define WHO_ALICE 2
#define WHO_BOB   4

static sh_net_user g_users[3];
static int         g_nusers = 0;
static uint64_t    g_slot_keys[SH_NET_MAX_PLAYERS];
static int         g_is_host = 1, g_is_mp = 1, g_local_peer = -1, g_host_peer = -1, g_peer_count = 3;
static uint64_t    g_now = 1000;
static void       *g_local_player = NULL;

typedef struct sent_frame {
    uint8_t  pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t   len;
    int      to_host;
    uint16_t peer_mask;
} sent_frame;
static sent_frame g_sent[16];
static int        g_nsent = 0;
static int        g_nstock = 0;
static uint16_t   g_stock_mask = 0;
static int        g_stock_local = 0;

static void clear_sent(void)
{
    g_nsent = 0;
    g_nstock = 0;
    g_stock_mask = 0;
    g_stock_local = 0;
}

/* The lobby's users, in lobby order: who is in the session now (WHO_* bits). */
static void set_people(int who)
{
    static const struct { int bit; uint64_t key; int peer; const char *name; } k_people[] = {
        { WHO_HOST, KEY_HOST, -1, "Host" }, { WHO_ALICE, KEY_ALICE, 0, "Alice" }, { WHO_BOB, KEY_BOB, 1, "Bob" }
    };
    int i;
    g_nusers = 0;
    memset(g_users, 0, sizeof g_users);
    for (i = 0; i < 3; i++) {
        if (!(who & k_people[i].bit)) continue;
        g_users[g_nusers].key = k_people[i].key;
        g_users[g_nusers].peer = k_people[i].peer;
        strcpy_s(g_users[g_nusers].name, sizeof g_users[g_nusers].name, k_people[i].name);
        g_nusers++;
    }
}

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < PEER_TEST_ENTS; i++)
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
static int f_origin(void *ent, float out[3]) { (void)ent; out[0] = out[1] = out[2] = 0.0f; return 1; }
static int f_slots(void) { return 3; }
static uint32_t f_slot_spawn_id(int slot)
{
    if (slot >= 0 && slot < 3 && g_ents[slot].alive) return g_ents[slot].id;
    return SH_SCRIPT_SPAWN_ID_NONE;
}
static void *f_local_player(void) { return g_local_player; }

static int f_net_is_host(void) { return g_is_host; }
static int f_net_is_mp(void) { return g_is_mp; }
static int f_net_peer_count(void) { return g_peer_count; }
static int f_net_local_peer(void) { return g_local_peer; }
static int f_net_player_target(void *player, uint16_t *out_mask, int *out_is_local, int *out_peer_index)
{
    if (!player) return 0;
    if (out_mask) *out_mask = 0;
    if (out_is_local) *out_is_local = player == g_local_player;
    if (out_peer_index) *out_peer_index = -1;
    return 1;
}
static int f_net_send_reliable(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
    (void)msg_id; (void)payload; (void)len;
    g_nstock++;
    g_stock_mask = peer_mask;
    g_stock_local = also_local;
    return 1;
}
static uint64_t f_net_now_ms(void) { return g_now; }
static int f_net_send_custom(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask)
{
    if (g_nsent < 16 && len <= SH_NET_CUSTOM_MAX_PACKET) {
        memcpy(g_sent[g_nsent].pkt, pkt, len);
        g_sent[g_nsent].len = len;
        g_sent[g_nsent].to_host = to_host;
        g_sent[g_nsent].peer_mask = peer_mask;
        g_nsent++;
    }
    return 1;
}
static int f_net_ensure_recv_hook(void) { return 1; }
static int f_net_host_peer(void) { return g_is_host ? -1 : g_host_peer; }
static int f_net_peer_unacked(int peer) { return (peer >= 0 && peer < 16) ? 0 : -1; }
static int f_net_users(sh_net_user *out, int cap)
{
    int n = g_nusers < cap ? g_nusers : cap;
    memcpy(out, g_users, (size_t)n * sizeof *out);
    return n;
}
static int f_net_slot_user(int slot, uint64_t *key)
{
    if (slot < 0 || slot >= SH_NET_MAX_PLAYERS || !g_slot_keys[slot]) return 0;
    *key = g_slot_keys[slot];
    return 1;
}

static int g_voice;
static int f_voice(uint64_t key) { return key == KEY_ALICE ? g_voice : 7; }

static const sh_script_net_engine g_fake_net = {
    f_net_is_host, f_net_is_mp, f_net_peer_count, f_net_local_peer, f_net_player_target, f_net_send_reliable,
    f_net_now_ms, f_net_send_custom, f_net_ensure_recv_hook, f_net_host_peer, f_net_peer_unacked, f_net_users,
    f_net_slot_user, NULL, f_voice, NULL, NULL, NULL
};
static sh_script_engine g_fake_eng;

/* ---- the script side ---- */

static int l_test_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= PEER_TEST_ENTS || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, &g_ents[idx]);
    return 1;
}

static char g_trace[4096];
static int l_test_trace(lua_State *L)
{
    const char *s = luaL_checkstring(L, 1);
    if (strlen(g_trace) + strlen(s) + 2 < sizeof g_trace) {
        strcat_s(g_trace, sizeof g_trace, s);
        strcat_s(g_trace, sizeof g_trace, "|");
    }
    return 0;
}

static const sh_script_api_row k_test_rows[] = {
    { "test_ent",   l_test_ent,   SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 },
    { "test_trace", l_test_trace, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 }
};

static const char *g_src_text = NULL;
static int src_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (!strcmp(salt, "peertest") && g_src_text) { fn(fc, "main.lua"); return 1; }
    return 0;
}
static int src_read(void *c, const char *salt, const char *rel, char **out, size_t *len)
{
    (void)c;
    if (strcmp(salt, "peertest") || strcmp(rel, "main.lua") || !g_src_text) return 0;
    *len = strlen(g_src_text);
    *out = _strdup(g_src_text);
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

static int run_lua(const char *src)
{
    sh_script_mod_desc m = { "peertest", "Peer Test" };
    sh_script_map_end();
    g_src_text = src;
    if (sh_script_map_start(&m, 1, &g_src, 1, 0.0) != 1) {
        g_log[0] = 0;
        sh_script_log_read("peertest", log_cb, NULL);
        printf("Lua failed: %s\n", g_log);
        return 0;
    }
    return 1;
}

static int mod_running(void)
{
    if (sh_script_status("peertest") == SH_SCRIPT_RUNNING) return 1;
    g_log[0] = 0;
    sh_script_log_read("peertest", log_cb, NULL);
    printf("the test mod stopped:\n%s\n", g_log);
    return 0;
}

/* One 0x32 frame from `sender`, as idLobby::HandleReliableMsg hands it over. */
static void deliver(int sender, const uint8_t *pkt, size_t len)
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

/* Runs the script's next STEPS function inside the running mod (its net.on('step') listener hears `sender`). */
#define STEP_LUA "STEP = 0\nnet.on('step', function() STEP = STEP + 1; STEPS[STEP]() end)\n"
static void step(int sender)
{
    static const uint8_t pkt[] = { 'S', 'H', 1, SH_NET_SUBOP_MSG, 8, 'p', 'e', 'e', 'r', 't', 'e', 's', 't',
                                   4, 's', 't', 'e', 'p', SH_NET_TAG_NIL };
    g_now += 1000;
    deliver(sender, pkt, sizeof pkt);
}

#define EXPECT_ERR_LUA \
    "local function expect_err(fn, want)\n" \
    "    local ok, err = pcall(fn)\n" \
    "    assert(not ok, 'expected the error: ' .. want)\n" \
    "    assert(string.find(tostring(err), want, 1, true), 'expected ' .. want .. ', got ' .. tostring(err))\n" \
    "end\n"

static void setup(void)
{
    memset(g_ents, 0, sizeof g_ents);
    g_ents[0].id = 0x01000001u; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER; g_ents[0].cls = "idPlayer";
    g_ents[1].id = 0x01000002u; g_ents[1].kind = SH_SCRIPT_KIND_PLAYER; g_ents[1].cls = "idPlayer";
    g_ents[2].id = 0x01000003u; g_ents[2].kind = SH_SCRIPT_KIND_PLAYER; g_ents[2].cls = "idPlayer";
    g_ents[3].id = 0x0100ABCDu; g_ents[3].kind = SH_SCRIPT_KIND_OTHER;  g_ents[3].cls = "idProp2";
    g_ents[0].alive = g_ents[1].alive = g_ents[2].alive = g_ents[3].alive = 1;
    memset(g_slot_keys, 0, sizeof g_slot_keys);
    g_slot_keys[0] = KEY_HOST;
    g_slot_keys[1] = KEY_ALICE;
    g_slot_keys[2] = KEY_BOB;
    set_people(WHO_HOST | WHO_ALICE | WHO_BOB);

    memset(&g_fake_eng, 0, sizeof g_fake_eng);
    g_fake_eng.resolve = f_resolve;
    g_fake_eng.spawn_id = f_spawn_id;
    g_fake_eng.slots = f_slots;
    g_fake_eng.slot_spawn_id = f_slot_spawn_id;
    g_fake_eng.kind = f_kind;
    g_fake_eng.origin = f_origin;
    g_fake_eng.class_name = f_class_name;
    g_fake_eng.is_class = f_is_class;
    g_fake_eng.local_player = f_local_player;
    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_set_engine(&g_fake_eng);
    sh_script_player_register();
    sh_script_api_register();
    sh_script_net_set_engine(&g_fake_net);
    sh_script_net_register();
    sh_script_net_peer_register();
    sh_script_api_add_rows(k_test_rows, sizeof k_test_rows / sizeof k_test_rows[0]);
}

static void as_host(void)
{
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_is_host = 1; g_is_mp = 1; g_local_peer = -1; g_host_peer = -1; g_peer_count = 3;
    g_local_player = &g_ents[0];
}

/* ---- 1. The host: the people, their players and slots, the numbering and peer handles as targets ---- */

static void test_host_people(void)
{
    static const uint8_t from_bob[] = { 'S', 'H', 1, SH_NET_SUBOP_MSG, 8, 'p', 'e', 'e', 'r', 't', 'e', 's', 't',
                                        1, 'x', SH_NET_TAG_INT, 9, 0, 0, 0, 0, 0, 0, 0 };
    setup();
    as_host();
    sh_script_net_reset();
    clear_sent();
    g_trace[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        EXPECT_ERR_LUA
        STEP_LUA
        "local hostp, alice, bob, prop = test_ent(0), test_ent(1), test_ent(2), test_ent(3)\n"
        "local ps = net.peers()\n"
        "assert(#ps == 3, #ps)\n"
        "assert(ps[1]:exists() and ps[1]:is_host() and ps[1]:index() == -1 and ps[1]:name() == 'Host')\n"
        "assert(not ps[2]:is_host() and ps[2]:index() == 0 and ps[2]:name() == 'Alice')\n"
        "assert(not ps[3]:is_host() and ps[3]:index() == 1 and ps[3]:name() == 'Bob')\n"
        "assert(ps[1]:player() == hostp and ps[2]:player() == alice and ps[3]:player() == bob)\n"
        "assert(net.peer(-1) == ps[1] and net.peer(0) == ps[2] and net.peer(1) == ps[3])\n"
        "assert(net.peers()[2] == ps[2] and net.peer(5) == nil)\n"
        "assert(tostring(ps[2]) == 'peer')\n"
        "assert(hostp:slot() == 0 and alice:slot() == 1 and bob:slot() == 2)\n"
        "assert(net.slot_player(0) == hostp and net.slot_player(2) == bob)\n"
        "assert(net.slot_player(3) == nil and net.slot_player(11) == nil)\n"
        "assert(net.local_peer() == -1)\n"
        "assert(net.player_peer(hostp) == -1 and net.player_peer(alice) == 0 and net.player_peer(bob) == 1)\n"
        "expect_err(function() net.peer('x') end, '\"net.peer\" needs a peer index (-1 for the host, 0 to 15 for a client), got string')\n"
        "expect_err(function() net.peer() end, '\"net.peer\" needs a peer index (-1 for the host, 0 to 15 for a client), got nothing')\n"
        "expect_err(function() net.peer(0.5) end, '\"net.peer\" needs a peer index (-1 for the host, 0 to 15 for a client), got number')\n"
        "expect_err(function() net.slot_player(12) end, '\"net.slot_player\" needs a player slot, 0 to 11')\n"
        "expect_err(function() net.slot_player(-1) end, '\"net.slot_player\" needs a player slot, 0 to 11')\n"
        "expect_err(function() net.slot_player('a') end, '\"net.slot_player\" needs a player slot, 0 to 11')\n"
        "expect_err(function() ps[1].name(prop) end, '\"name\" needs a peer here, got an entity')\n"
        "expect_err(function() ps[1].index(5) end, '\"index\" needs a peer here, got number')\n"
        "expect_err(function() ps[1].player({}) end, '\"player\" needs a peer here, got table')\n"
        "expect_err(function() ps[1].is_host() end, '\"is_host\" needs a peer here, got nothing')\n"
        "-- A peer as a target: the host's own person is this machine, a client's is its peer\n"
        "net.on('x', function(sender, v) test_trace('X:' .. sender .. ':' .. tostring(v) .. ':' .. tostring(net.peer(sender) == ps[3])) end)\n"
        "assert(net.send(net.peer(1), 'x', 1) == true)\n"
        "assert(net.send(net.peer(-1), 'x', 2) == true)\n"
        "assert(net.show_message(net.peer(0), 'hi') == true)\n"
        "A, B = net.peer(0), net.peer(1)\n"
        "STEPS = {\n"
        "    function()\n"
        "        test_trace('S1:' .. tostring(A:exists()) .. ':' .. tostring(A:name()) .. ':' .. tostring(A:index()) .. ':' ..\n"
        "            tostring(A:is_host()) .. ':' .. tostring(A:player()) .. ':' .. tostring(net.peer(0)) .. ':' ..\n"
        "            #net.peers() .. ':' .. tostring(A) .. ':' .. tostring(net.send(A, 'x', 3)))\n"
        "    end,\n"
        "    function()\n"
        "        local again = net.peer(0)\n"
        "        test_trace('S2:' .. tostring(A:exists()) .. ':' .. tostring(again ~= A) .. ':' .. tostring(again:exists()) ..\n"
        "            ':' .. again:name() .. ':' .. tostring(again:player() == alice))\n"
        "    end,\n"
        "    function()\n"
        "        test_trace('S3:' .. tostring(B:exists()) .. ':' .. tostring(net.peer(1):exists()) .. ':' ..\n"
        "            tostring(net.peer(1) == B) .. ':' .. tostring(B:player()))\n"
        "    end,\n"
        "}\n"
    ));
    /* Bob's message went to his peer; the host's own person heard it here, as the host (-1). */
    CHECK(g_nsent == 1 && g_sent[0].to_host == 0 && g_sent[0].peer_mask == (1u << 1));
    CHECK(g_nstock == 1 && g_stock_mask == (1u << 0) && g_stock_local == 0);
    CHECK(!strcmp(g_trace, "X:-1:2:false|"));
    /* A message from Bob's machine: its sender is his peer index. */
    g_trace[0] = 0;
    g_now += 1000;
    deliver(1, from_bob, sizeof from_bob);
    CHECK(!strcmp(g_trace, "X:1:9:true|"));

    /* Alice leaves: her handle is gone, and a send to it goes nowhere. */
    g_trace[0] = 0;
    clear_sent();
    set_people(WHO_HOST | WHO_BOB);
    step(1);
    CHECK(!strcmp(g_trace, "S1:false:nil:nil:false:nil:nil:2:peer (gone):false|"));
    CHECK(g_nsent == 0);
    /* She comes back: a new presence, and the old handle stays gone. */
    g_trace[0] = 0;
    set_people(WHO_HOST | WHO_ALICE | WHO_BOB);
    step(1);
    CHECK(!strcmp(g_trace, "S2:false:true:true:Alice:true|"));
    /* Bob leaves and comes back between the mod's reads: the pump saw him gone, so he too is a new presence. */
    g_trace[0] = 0;
    set_people(WHO_HOST | WHO_ALICE);
    g_now += 1000;
    sh_script_net_pump();
    set_people(WHO_HOST | WHO_ALICE | WHO_BOB);
    step(0);
    CHECK(!strcmp(g_trace, "S3:false:true:false:nil|"));
    CHECK(mod_running());
    sh_script_map_end();
}

/* ---- 2. Solo: one person, the local one, without lobby users ---- */

static void test_solo(void)
{
    setup();
    as_host();
    g_is_mp = 0; g_peer_count = 1;
    g_nusers = 0;
    memset(g_slot_keys, 0, sizeof g_slot_keys);
    sh_script_net_reset();
    clear_sent();
    CHECK(run_lua(
        "api = 1\n"
        "local me = test_ent(0)\n"
        "local ps = net.peers()\n"
        "assert(#ps == 1 and ps[1]:exists() and ps[1]:is_host() and ps[1]:index() == -1 and ps[1]:name() == nil)\n"
        "assert(ps[1]:slot()==0 and ps[1]:team()==nil and ps[1]:ping()==nil and ps[1]:voice_state()==nil)\n"
        "assert(ps[1]:player() == player.local_player() and ps[1]:player() == me)\n"
        "assert(net.peer(-1) == ps[1] and net.peer(0) == nil)\n"
        "assert(me:slot() == 0 and net.slot_player(0) == me)\n"
        "assert(net.player_peer(me) == -1 and net.local_peer() == -1)\n"
        "assert(net.send(ps[1], 'x', 1) == true)\n"
    ));
    CHECK(g_nsent == 0);
    CHECK(mod_running());
    sh_script_map_end();
}

/* ---- 3. A client (Alice's machine): the same numbers, sends to the host only ---- */

static void test_client_numbering(void)
{
    /* From the host's connection (Alice's peer 3) and from a connection that is not the host's. */
    static const uint8_t from[] = { 'S', 'H', 1, SH_NET_SUBOP_MSG, 8, 'p', 'e', 'e', 'r', 't', 'e', 's', 't',
                                    4, 'f', 'r', 'o', 'm', SH_NET_TAG_INT, 9, 0, 0, 0, 0, 0, 0, 0 };
    int i, to_host = 0;
    setup();
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_is_host = 0; g_is_mp = 1; g_local_peer = 0; g_host_peer = 3; g_peer_count = 2;
    g_local_player = &g_ents[1];
    sh_script_net_reset();
    clear_sent();
    g_trace[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        EXPECT_ERR_LUA
        "local hostp, alice, bob = test_ent(0), test_ent(1), test_ent(2)\n"
        "assert(net.local_peer() == 0)\n"
        "local me, host = net.peer(net.local_peer()), net.peer(-1)\n"
        "assert(me:name() == 'Alice' and not me:is_host() and me:player() == player.local_player() and me:player() == alice)\n"
        "assert(host:is_host() and host:name() == 'Host' and host:player() == hostp)\n"
        "assert(net.player_peer(hostp) == -1 and net.player_peer(alice) == 0 and net.player_peer(bob) == 1)\n"
        "assert(alice:slot() == 1 and net.slot_player(1) == alice)\n"
        "net.on('from', function(sender, v)\n"
        "    test_trace('F:' .. sender .. ':' .. tostring(v) .. ':' .. tostring(net.peer(sender) == host))\n"
        "end)\n"
        "assert(net.send(host, 'hello', 1) == true)\n"
        "assert(net.send(-1, 'hello', 2) == true)\n"
        "assert(net.send(nil, 'hello', 3) == true)\n"
        "assert(net.send('local', 'from', 4) == true)\n"
        "expect_err(function() net.send(net.peer(1), 'hello', 5) end, '\"net.send\" on a client sends to the host; this peer is another client')\n"
        "expect_err(function() net.send(1, 'hello', 5) end, '\"net.send\" on a client sends to the host (nil, \"host\" or -1) or to \"local\"')\n"
    ));
    /* Three sends to the host; the local one heard here with this machine's own number. */
    for (i = 0; i < g_nsent; i++) if (g_sent[i].to_host == 1) to_host++;
    CHECK(g_nsent == 3 && to_host == 3);
    CHECK(!strcmp(g_trace, "F:0:4:false|"));
    /* The host's connection is the host (-1) to every handler; another connection keeps its index. */
    g_trace[0] = 0;
    g_now += 1000;
    deliver(3, from, sizeof from);
    g_now += 1000;
    deliver(5, from, sizeof from);
    CHECK(!strcmp(g_trace, "F:-1:9:true|F:5:9:false|"));
    CHECK(mod_running());
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static void test_presence(void)
{
    static const char *const reasons[] = {
        "LOBBY_DISCONNECTED_ACCESS_DENIED", "LOBBY_DISCONNECTED_BANNED", "LOBBY_DISCONNECTED_FULL",
        "LOBBY_DISCONNECTED_KICKED", "LOBBY_DISCONNECTED_NOTFOUND", "LOBBY_DISCONNECTED_QUIT_NORMALLY",
        "LOBBY_DISCONNECTED_STEAM_CLIENT_CRASHED", "LOBBY_DISCONNECTED_STEAM_UNAVAILABLE",
        "LOBBY_DISCONNECTED_TIMEOUT", "LOBBY_DISCONNECTED_TOO_MANY_LOBBIES",
        "LOBBY_DISCONNECTED_UNKNOWN", "LOBBY_NEVER_CONNECTED", "LOBBY_NOT_DISCONNECTED"
    };
    setup();
    as_host();
    g_voice = 0;
    g_users[1].team = 3;
    g_users[0].ping = g_users[2].ping = 9999;
    g_users[1].ping = 91;
    g_trace[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        EXPECT_ERR_LUA
        STEP_LUA
        "local a=net.peer(0); local b=net.peer(1)\n"
        "assert(net.peer(-1):ping()==0 and b:ping()==nil)\n"
        "assert(a:slot()==1 and a:player():slot()==1 and a:team()==3 and a:ping()==91)\n"
        "assert(a:voice_state()=='VOICECHAT_STATE_NO_MIC' and b:voice_state()==nil)\n"
        "expect_err(function() a.team(1) end, 'needs a peer')\n"
        "expect_err(function() a.ping({}) end, 'needs a peer')\n"
        "expect_err(function() a.slot(1) end, 'needs a peer')\n"
        "expect_err(function() a.voice_state(1) end, 'needs a peer')\n"
        "on.peer_leave('leaving',function(p,why) assert(p:exists() and p:name()=='Alice'); test_trace(why) end)\n"
        "on.peer_join('new',function(p) assert(p~=a and p:name()=='Alice' and not a:exists()); test_trace('joined') end)\n"
        "STEPS={function() assert(a:voice_state()=='VOICECHAT_STATE_MUTED_LOCAL') end,\n"
        " function() assert(a:voice_state()=='VOICECHAT_STATE_NOT_TALKING') end,\n"
        " function() assert(a:voice_state()=='VOICECHAT_STATE_TALKING') end,\n"
        " function() assert(a:voice_state()==nil) end,\n"
        " function() assert(not a:exists() and not a:team() and not a:ping() and not a:slot() and not a:voice_state());\n"
        " assert(net.peers()[2]==b and b:slot()==2 and b:player()==test_ent(2)); test_trace('compacted') end}\n"
    ));
    g_voice = 1; step(0);
    g_voice = 4; step(0);
    g_voice = 5; step(0);
    g_voice = 7; step(0);
    CHECK(mod_running());
    for (size_t i = 0; i < sizeof reasons / sizeof *reasons; i++) {
        g_trace[0] = 0;
        sh_script_net_peer_leave(KEY_ALICE, i == 10 ? NULL : reasons[i]);
        CHECK(strstr(g_trace, reasons[i]) == g_trace);
        set_people(WHO_HOST | WHO_BOB);
        sh_script_net_left(1u << 0);
        if (i == 0) { step(1); CHECK(strstr(g_trace, "compacted|") != NULL); }
        set_people(WHO_HOST | WHO_ALICE | WHO_BOB);
        sh_script_net_peer_join(KEY_ALICE);
        CHECK(strstr(g_trace, "joined|") != NULL);
    }
    CHECK(mod_running());
    sh_script_map_end();
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_PEER_JOIN) && !sh_script_hook_active(SH_SCRIPT_HOOK_PEER_LEAVE));
}

int main(void)
{
    test_presence();
    test_host_people();
    test_solo();
    test_client_numbering();
    if (g_fail) return 1;
    printf("script_api_net_peer_test: ok\n");
    return 0;
}
