/* script_api_net_test.c -- offline pure-C + Lua VM unit tests for:
 *   - Phase 2 Lane M1: Host-driven stock SnapMap presentation messages (0x18, 0x7D-0x85)
 *   - Phase 6 Lane M2: Client presentation realm enforcement (net.realm, net.is_client)
 *   - Phase 6 Lane M3: Rate-capped custom 0x32 messaging (net.send, net.on) and
 *     replicated variables (net.set_var, net.var, net.on_var) with mod-salt isolation.
 *   - Typed services: typed, directed channels (net.on opts, CALL frames, l_net_on, l_net_send), net.var
 *     (l_net_get_var) and net.limits (l_net_limits), entity net vars (e:set_net_var, e:net_var, on.net_var:
 *     l_set_net_var, l_net_var, l_on_net_var) on the host and on a client, their cap, and the late joiner's state
 *     (SYNC_REQ, VAR_SYNC then ENT_SYNC, paced by the peer's queue). */
#include "../src/backend/script/api/player/script_api_player.h"
#include <windows.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/net/script_api_net.h"
#include "player_skin.h"
#include "player_hud.h"
#include "script/script_handles.h"

static int g_fail = 0;
#define NET_TEST_HOST_TARGET SH_NET_MAX_PEERS   /* sh_script_net_queued_bytes: the host, from a client */
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

/* ---- fake entities & net engine ---- */

typedef struct fake_ent {
    uint32_t    id;
    int         alive;
    int         kind;
    const char *cls;
    int         is_local;
    int         peer_index;
} fake_ent;

#define NET_TEST_ENTS 4
static fake_ent g_ents[NET_TEST_ENTS];

typedef struct recorded_send {
    int      msg_id;
    uint8_t  payload[SH_NET_MAX_PAYLOAD];
    size_t   len;
    int      also_local;
    uint16_t peer_mask;
} recorded_send;

typedef struct recorded_custom {
    uint8_t  pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t   len;
    int      to_host;
    uint16_t peer_mask;
} recorded_custom;

static recorded_send   g_sends[32];
static int             g_nsends = 0;
static recorded_custom g_customs[32];
static int             g_ncustoms = 0;
static int             g_ensure_hook_calls = 0;
static int             g_fake_is_host = 1;
static int             g_fake_is_mp = 0;
static int             g_fake_peer_count = 1;
static int             g_fake_local_peer = -1;
static uint64_t        g_fake_now_ms = 1000;
/* The reliable queues: which peers are connected, the host's peer index on a client, each peer's unacknowledged
 * bytes (grown by every send while g_fake_track, as QueueReliableMessage's counter grows), and every wire call. */
static uint16_t        g_fake_connected = 0xFFFFu;
static int             g_fake_host_peer = 0;
static int             g_fake_unacked[16];
static int             g_fake_track = 0;
static int             g_send_calls = 0;
static uint16_t        g_last_mask = 0;
static int             g_last_to_host = 0;
/* The late joiner's frames (VAR_SYNC, ENT_SYNC) sent to the watched peers: pairs counted, order checked (no map
 * variable after an entity net var), each frame kept. */
#define NET_TEST_SYNC_LOG 40
static uint16_t        g_sync_watch = 0;
static int             g_sync_var_pairs = 0, g_sync_ent_pairs = 0, g_sync_order_bad = 0, g_sync_frames = 0;
static recorded_custom g_sync_log[NET_TEST_SYNC_LOG];
static int             g_nsync_log = 0;

static void sync_watch(uint16_t mask)
{
    g_sync_watch = mask;
    g_sync_var_pairs = g_sync_ent_pairs = g_sync_order_bad = g_sync_frames = 0;
    g_nsync_log = 0;
}

static void clear_sends(void)
{
    g_send_calls = 0;
    g_last_mask = 0;
    g_last_to_host = 0;
    g_nsends = 0;
    memset(g_sends, 0, sizeof g_sends);
    g_ncustoms = 0;
    memset(g_customs, 0, sizeof g_customs);
}

static void *f_resolve(uint32_t id)
{
    int i;
    for (i = 0; i < NET_TEST_ENTS; i++)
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
    (void)ent;
    out[0] = 10.0f; out[1] = 20.0f; out[2] = 30.0f;
    return 1;
}
static int f_slots(void) { return 2; }
static uint32_t f_slot_spawn_id(int idx)
{
    if (idx >= 0 && idx < 2 && g_ents[idx].alive) return g_ents[idx].id;
    return SH_SCRIPT_SPAWN_ID_NONE;
}
static int f_difficulty(int *level) { if (level) *level = 2; return 1; }
static void *g_fake_local_player_ent = NULL;
static void *f_local_player(void) { return g_fake_local_player_ent; }

static sh_script_engine g_fake_script_eng;

static int f_net_is_host(void) { return g_fake_is_host; }
static int f_net_is_mp(void) { return g_fake_is_mp; }
static int f_net_peer_count(void) { return g_fake_peer_count; }
static int f_net_local_peer(void) { return g_fake_local_peer; }
static uint64_t f_net_now_ms(void) { return g_fake_now_ms; }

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

static void fake_charge(size_t len, int to_host, uint16_t peer_mask)
{
    g_send_calls++;
    g_last_mask = peer_mask;
    g_last_to_host = to_host;
    if (!g_fake_track) return;
    if (to_host) { g_fake_unacked[g_fake_host_peer] += (int)len + 1; return; }
    for (int p = 0; p < 16; p++)
        if ((peer_mask & g_fake_connected) & (1u << p)) g_fake_unacked[p] += (int)len + 1;
}

static int f_net_host_peer(void) { return g_fake_is_host ? -1 : g_fake_host_peer; }
static int f_net_peer_unacked(int peer)
{
    if (peer < 0 || peer > 15 || !(g_fake_connected & (1u << peer))) return -1;
    return g_fake_unacked[peer];
}

static int f_net_send_reliable(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
    if (peer_mask) fake_charge(len, 0, peer_mask);
    if (g_nsends < 32 && len <= SH_NET_MAX_PAYLOAD) {
        recorded_send *s = &g_sends[g_nsends++];
        s->msg_id = msg_id;
        memcpy(s->payload, payload, len);
        s->len = len;
        s->also_local = also_local;
        s->peer_mask = peer_mask;
    }
    return 1;
}

static int f_net_send_custom(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask)
{
    fake_charge(len, to_host, peer_mask);
    if (!to_host && (peer_mask & g_sync_watch) && len > 6u && len <= SH_NET_CUSTOM_MAX_PACKET &&
        (pkt[3] == SH_NET_SUBOP_VAR_SYNC || pkt[3] == SH_NET_SUBOP_ENT_SYNC)) {
        uint8_t pairs = pkt[5u + pkt[4]];
        g_sync_frames++;
        if (pkt[3] == SH_NET_SUBOP_VAR_SYNC) {
            if (g_sync_ent_pairs) g_sync_order_bad = 1;
            g_sync_var_pairs += pairs;
        } else {
            g_sync_ent_pairs += pairs;
        }
        if (g_nsync_log < NET_TEST_SYNC_LOG) {
            memcpy(g_sync_log[g_nsync_log].pkt, pkt, len);
            g_sync_log[g_nsync_log].len = len;
            g_sync_log[g_nsync_log].peer_mask = peer_mask;
            g_nsync_log++;
        }
    }
    if (g_ncustoms < 32 && len <= SH_NET_CUSTOM_MAX_PACKET) {
        recorded_custom *c = &g_customs[g_ncustoms++];
        memcpy(c->pkt, pkt, len);
        c->len = len;
        c->to_host = to_host;
        c->peer_mask = peer_mask;
    }
    return 1;
}

static int f_net_ensure_recv_hook(void)
{
    g_ensure_hook_calls++;
    return 1;
}

/* No lobby users here: the session's one person is the local one (script_api_net_peer_test.c tests the people). */
static int f_net_users(sh_net_user *out, int cap) { (void)out; (void)cap; return 0; }
static int f_net_slot_user(int slot, uint64_t *key) { (void)slot; (void)key; return 0; }

static const sh_script_net_engine g_fake_net_eng = {
    f_net_is_host,
    f_net_is_mp,
    f_net_peer_count,
    f_net_local_peer,
    f_net_player_target,
    f_net_send_reliable,
    f_net_now_ms,
    f_net_send_custom,
    f_net_ensure_recv_hook,
    f_net_host_peer,
    f_net_peer_unacked,
    f_net_users,
    f_net_slot_user, NULL, NULL, NULL, NULL, NULL
};

/* Test-only Lua helper to push a fake entity handle by index. */
static int l_test_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= NET_TEST_ENTS || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, &g_ents[idx]);
    return 1;
}

/* Test-only Lua helper to record observed strings from multi-mod / callback tests. */
static char g_trace_buf[4096];
static int l_test_trace(lua_State *L)
{
    const char *s = luaL_checkstring(L, 1);
    if (strlen(g_trace_buf) + strlen(s) + 2 < sizeof g_trace_buf) {
        strcat_s(g_trace_buf, sizeof g_trace_buf, s);
        strcat_s(g_trace_buf, sizeof g_trace_buf, "|");
    }
    return 0;
}

static const sh_script_api_row k_test_rows[] = {
    { "test_ent",   l_test_ent,   SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 },
    { "test_trace", l_test_trace, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, SH_API_NO_UPVALUE, 1 }
};

/* Minimal multi-mod in-memory script source */
static const char *g_src_text = NULL;
static const char *g_src_mod_a = NULL;
static const char *g_src_mod_b = NULL;
static int src_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (!strcmp(salt, "nettest") && g_src_text)  { fn(fc, "main.lua"); return 1; }
    if (!strcmp(salt, "moda1111") && g_src_mod_a) { fn(fc, "main.lua"); return 1; }
    if (!strcmp(salt, "modb2222") && g_src_mod_b) { fn(fc, "main.lua"); return 1; }
    return 0;
}
static int src_read(void *c, const char *salt, const char *rel, char **out, size_t *len)
{
    const char *txt = NULL;
    (void)c;
    if (strcmp(rel, "main.lua")) return 0;
    if (!strcmp(salt, "nettest")) txt = g_src_text;
    else if (!strcmp(salt, "moda1111")) txt = g_src_mod_a;
    else if (!strcmp(salt, "modb2222")) txt = g_src_mod_b;
    if (!txt) return 0;
    *len = strlen(txt);
    *out = _strdup(txt);
    return 1;
}
static void src_rel(void *c, char *p) { (void)c; free(p); }
static const sh_script_source g_src = { NULL, src_list, src_read, src_rel };

static char g_log_buf[65536];
static void log_cb(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log_buf) + strlen(line) + 2 < sizeof g_log_buf) {
        strcat_s(g_log_buf, sizeof g_log_buf, line);
        strcat_s(g_log_buf, sizeof g_log_buf, "\n");
    }
}

/* 1 when the test mod's log holds `text`. */
static int log_has(const char *text)
{
    g_log_buf[0] = 0;
    sh_script_log_read("nettest", log_cb, NULL);
    return strstr(g_log_buf, text) != NULL;
}

/* 1 while the test mod runs; its log otherwise. */
static int mod_running(void)
{
    if (sh_script_status("nettest") == SH_SCRIPT_RUNNING) return 1;
    g_log_buf[0] = 0;
    sh_script_log_read("nettest", log_cb, NULL);
    printf("the test mod stopped:\n%s\n", g_log_buf);
    return 0;
}

/* One 0x32 frame (the bytes after the wire byte) from `sender`, as idLobby::HandleReliableMsg hands it over. */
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

/* Runs the script's next STEPS function inside the running mod: its net.on('step') listener (STEP_LUA) hears a
 * message from `sender`. */
#define STEP_LUA "STEP = 0\nnet.on('step', function() STEP = STEP + 1; STEPS[STEP]() end)\n"
static void step(int sender)
{
    static const uint8_t pkt[] = { 'S', 'H', 1, SH_NET_SUBOP_MSG, 7, 'n', 'e', 't', 't', 'e', 's', 't',
                                   4, 's', 't', 'e', 'p', SH_NET_TAG_NIL };
    deliver(sender, pkt, sizeof pkt);
}

/* A client's request for the test mod's state. */
static const uint8_t k_sync_req[] = { 'S', 'H', 1, SH_NET_SUBOP_SYNC_REQ, 7, 'n', 'e', 't', 't', 'e', 's', 't' };

#define EXPECT_ERR_LUA \
    "local function expect_err(fn, want)\n" \
    "    local ok, err = pcall(fn)\n" \
    "    assert(not ok, 'expected the error: ' .. want)\n" \
    "    assert(string.find(tostring(err), want, 1, true), 'expected ' .. want .. ', got ' .. tostring(err))\n" \
    "end\n"

/* ---- 1. idBitMsg 48-byte layout offsets ---- */

static void test_bitmsg_layout(void)
{
    CHECK(sizeof(sh_net_bitmsg) == 48u);
    CHECK(offsetof(sh_net_bitmsg, write_data)     == 0x00u);
    CHECK(offsetof(sh_net_bitmsg, read_data)      == 0x08u);
    CHECK(offsetof(sh_net_bitmsg, max_size)       == 0x10u);
    CHECK(offsetof(sh_net_bitmsg, cur_size)       == 0x14u);
    CHECK(offsetof(sh_net_bitmsg, write_bit)      == 0x18u);
    CHECK(offsetof(sh_net_bitmsg, read_count)     == 0x1Cu);
    CHECK(offsetof(sh_net_bitmsg, read_bit)       == 0x20u);
    CHECK(offsetof(sh_net_bitmsg, allow_overflow) == 0x24u);
    CHECK(offsetof(sh_net_bitmsg, overflowed)     == 0x25u);
    CHECK(offsetof(sh_net_bitmsg, temp_value)     == 0x28u);
}

/* ---- 2. Wire byte encoders & roundtrip for all 10 verified stock opcodes ---- */

static void test_wire_encoders(void)
{
    uint8_t buf[SH_NET_MAX_PAYLOAD];
    size_t len = 0;
    sh_net_bitreader br;
    uint32_t v0, v1, v2;
    char str[64];

    /* 0x7D SendSnapMessage: NUL-terminated text + 32-bit LE style */
    CHECK(sh_net_encode_snap_message(buf, sizeof buf, "WAVE 2", 0x12345678, &len));
    CHECK(len == 11u);
    {
        static const uint8_t want[] = { 'W','A','V','E',' ','2',0x00, 0x78,0x56,0x34,0x12 };
        CHECK(memcmp(buf, want, sizeof want) == 0);
    }
    sh_net_br_init(&br, buf, len);
    CHECK(sh_net_br_read_string(&br, str, sizeof str) && strcmp(str, "WAVE 2") == 0);
    CHECK(sh_net_br_read_bits(&br, 32, &v0) && v0 == 0x12345678u);

    /* 0x7E / 0x7F / 0x84 / 0x85: 24-bit LE low-24 spawn ID */
    CHECK(sh_net_encode_spawn_id24(buf, sizeof buf, 0x01234567u, &len));
    CHECK(len == 3u);
    CHECK(buf[0] == 0x67u && buf[1] == 0x45u && buf[2] == 0x23u);
    sh_net_br_init(&br, buf, len);
    CHECK(sh_net_br_read_bits(&br, 24, &v0) && (v0 | 0x01000000u) == 0x01234567u);

    /* 0x80 PlaySnapSound: 3 x 32-bit LE (sound_id, flags, speaker_id) */
    CHECK(sh_net_encode_play_sound(buf, sizeof buf, 42, 0x11223344, 7, &len));
    CHECK(len == 12u);
    {
        static const uint8_t want[] = {
            0x44,0x33,0x22,0x11,
            0x07,0x00,0x00,0x00,
            0x2A,0x00,0x00,0x00
        };
        CHECK(memcmp(buf, want, sizeof want) == 0);
    }
    sh_net_br_init(&br, buf, len);
    CHECK(sh_net_br_read_bits(&br, 32, &v0) && v0 == 0x11223344u);
    CHECK(sh_net_br_read_bits(&br, 32, &v1) && v1 == 7u);
    CHECK(sh_net_br_read_bits(&br, 32, &v2) && v2 == 42u);

    /* 0x81 StopSnapSound & 0x83 StopSnapMusic: 1 x 32-bit LE */
    CHECK(sh_net_encode_stop_id(buf, sizeof buf, 0x01020304, &len));
    CHECK(len == 4u);
    CHECK(buf[0] == 0x04u && buf[1] == 0x03u && buf[2] == 0x02u && buf[3] == 0x01u);

    /* 0x82 PlaySnapMusic: 2-bit music_type + 32-bit music_id = 34 bits = 5 bytes!
     * (0xDEADBEEF << 2) | 3 = 0x03_7A_B6_FB_BF:
     * byte 0 = 0b11 | ((0xEF & 0x3F) << 2) = 0xBF
     * byte 1 = (0xDEADBEEF >> 6)  & 0xFF   = 0xFB
     * byte 2 = (0xDEADBEEF >> 14) & 0xFF   = 0xB6
     * byte 3 = (0xDEADBEEF >> 22) & 0xFF   = 0x7A
     * byte 4 = (0xDEADBEEF >> 30) & 0x03   = 0x03 */
    CHECK(sh_net_encode_play_music(buf, sizeof buf, (int32_t)0xDEADBEEFu, 3, &len));
    CHECK(len == 5u);
    CHECK(buf[0] == 0xBFu && buf[1] == 0xFBu && buf[2] == 0xB6u && buf[3] == 0x7Au && buf[4] == 0x03u);
    sh_net_br_init(&br, buf, len);
    CHECK(sh_net_br_read_bits(&br, 2, &v0) && v0 == 3u);
    CHECK(sh_net_br_read_bits(&br, 32, &v1) && v1 == 0xDEADBEEFu);

    /* 0x18 UpdateSnapClientHideShow: hide_count + hide_ids[] + show_count + show_ids[] */
    {
        const int32_t hides[] = { 10, 20 };
        const int32_t shows[] = { 30 };
        static const uint8_t want[] = {
            2,0,0,0,  10,0,0,0,  20,0,0,0,
            1,0,0,0,  30,0,0,0
        };
        CHECK(sh_net_encode_hide_show(buf, sizeof buf, hides, 2, shows, 1, &len));
        CHECK(len == 20u);
        CHECK(memcmp(buf, want, sizeof want) == 0);
    }

    /* Wire opcode framing sanity check (id + 0x33) */
    CHECK((SH_NET_MSG_HIDE_SHOW + SH_NET_WIRE_BASE)         == 0x4Bu);
    CHECK((SH_NET_MSG_SNAP_MESSAGE + SH_NET_WIRE_BASE)      == 0xB0u);
    CHECK((SH_NET_MSG_DEACTIVATE_CAMERA + SH_NET_WIRE_BASE) == 0xB8u);
}

/* ---- 3. Bounds, truncation, canary & invalid-arg refusal ---- */

static void test_bounds_and_truncation(void)
{
    uint8_t guarded[64];
    char big[1024];
    size_t len = 0;
    sh_net_bitreader br;
    char out[64];
    uint32_t style = 0;

    /* Guarded small buffer (cap=16, canary bytes at [16..63]) */
    memset(guarded, 0xCC, sizeof guarded);
    memset(big, 'A', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    CHECK(sh_net_encode_snap_message(guarded, 16u, big, 99, &len));
    CHECK(len == 16u); /* 11 'A' + 1 NUL + 4 style = 16 */
    CHECK(guarded[16] == 0xCCu && guarded[17] == 0xCCu && guarded[63] == 0xCCu);
    sh_net_br_init(&br, guarded, len);
    CHECK(sh_net_br_read_string(&br, out, sizeof out) && strlen(out) == 11u);
    CHECK(sh_net_br_read_bits(&br, 32, &style) && style == 99u);

    /* Oversized text into full buffer truncates cleanly to SH_NET_MAX_TEXT_LEN */
    {
        uint8_t full[SH_NET_MAX_PAYLOAD];
        CHECK(sh_net_encode_snap_message(full, sizeof full, big, 1, &len));
        CHECK(len == SH_NET_MAX_TEXT_LEN + 5u);
        CHECK(full[SH_NET_MAX_TEXT_LEN] == '\0');
    }

    /* Refusals */
    CHECK(!sh_net_encode_snap_message(guarded, 5u, "x", 0, &len));
    CHECK(!sh_net_encode_snap_message(guarded, 32u, "", 0, &len));
    CHECK(!sh_net_encode_snap_message(guarded, 32u, NULL, 0, &len));
    CHECK(!sh_net_encode_spawn_id24(guarded, 2u, 0x01000010u, &len));
    CHECK(!sh_net_encode_spawn_id24(guarded, 8u, 0u, &len));
    CHECK(!sh_net_encode_spawn_id24(guarded, 8u, SH_SCRIPT_SPAWN_ID_NONE, &len));
    CHECK(sh_net_encode_spawn_id24(guarded, 8u, 0x011FFFFEu, &len));
    CHECK(!sh_net_encode_spawn_id24(guarded, 8u, 0x10123u, &len));
    CHECK(!sh_net_encode_spawn_id24(guarded, 8u, 0x02010123u, &len));
    CHECK(!sh_net_encode_spawn_id24(guarded, 8u, 0x81010123u, &len));
    CHECK(!sh_net_valid_id(SH_SCRIPT_SPAWN_ID_NONE & SH_NET_ID_MASK));
    CHECK(!sh_net_encode_play_sound(guarded, 11u, 1, 2, 3, &len));
    CHECK(!sh_net_encode_stop_id(guarded, 3u, 1, &len));
    CHECK(!sh_net_encode_play_music(guarded, 4u, 1, 0, &len));
    CHECK(!sh_net_encode_play_music(guarded, 8u, 1, -1, &len));
    CHECK(!sh_net_encode_play_music(guarded, 8u, 1, 4, &len));
    CHECK(!sh_net_encode_hide_show(guarded, sizeof guarded, NULL, 0, NULL, 0, &len));
    CHECK(!sh_net_encode_hide_show(guarded, sizeof guarded, NULL, 1, NULL, 0, &len));
    {
        int32_t dummy[SH_NET_MAX_HIDE_SHOW_IDS + 2];
        memset(dummy, 0, sizeof dummy);
        CHECK(!sh_net_encode_hide_show(guarded, sizeof guarded, dummy, SH_NET_MAX_HIDE_SHOW_IDS + 1, NULL, 0, &len));
        CHECK(!sh_net_encode_hide_show(guarded, 12u, dummy, 2, NULL, 0, &len));
    }
}

/* ---- 4. Lua VM integration, routing, solo vs co-op vs client ---- */

static int run_lua(const char *src)
{
    sh_script_mod_desc m = { "nettest", "Net Test" };
    int started;
    sh_script_map_end();
    g_src_text = src;
    started = sh_script_map_start(&m, 1, &g_src, 1, 0.0);
    if (started != 1) {
        g_log_buf[0] = 0;
        sh_script_log_read("nettest", log_cb, NULL);
        printf("Lua failed (started=%d): %s\n", started, g_log_buf);
        return 0;
    }
    return 1;
}

static void setup_fake_env(void)
{
    memset(g_ents, 0, sizeof g_ents);
    /* [0]: local host player */
    g_ents[0].id = 0x01000001u; g_ents[0].alive = 1; g_ents[0].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[0].cls = "idPlayer"; g_ents[0].is_local = 1; g_ents[0].peer_index = -1;
    /* [1]: remote peer 1 player */
    g_ents[1].id = 0x01000002u; g_ents[1].alive = 1; g_ents[1].kind = SH_SCRIPT_KIND_PLAYER;
    g_ents[1].cls = "idPlayer"; g_ents[1].is_local = 0; g_ents[1].peer_index = 1;
    /* [2]: camera / transmission / codex SnapMap entity */
    g_ents[2].id = 0x0100ABCDu; g_ents[2].alive = 1; g_ents[2].kind = SH_SCRIPT_KIND_OTHER;
    g_ents[2].cls = "idSnapCamera"; g_ents[2].is_local = 0; g_ents[2].peer_index = -1;
    /* [3]: an entity that exists on this machine only (spawn id top byte 0x81: not networked) */
    g_ents[3].id = 0x81000005u; g_ents[3].alive = 1; g_ents[3].kind = SH_SCRIPT_KIND_OTHER;
    g_ents[3].cls = "idProp2"; g_ents[3].is_local = 0; g_ents[3].peer_index = -1;

    memset(&g_fake_script_eng, 0, sizeof g_fake_script_eng);
    g_fake_script_eng.resolve = f_resolve;
    g_fake_script_eng.spawn_id = f_spawn_id;
    g_fake_script_eng.slots = f_slots;
    g_fake_script_eng.slot_spawn_id = f_slot_spawn_id;
    g_fake_script_eng.kind = f_kind;
    g_fake_script_eng.origin = f_origin;
    g_fake_script_eng.difficulty = f_difficulty;
    g_fake_script_eng.class_name = f_class_name;
    g_fake_script_eng.is_class = f_is_class;
    g_fake_script_eng.local_player = f_local_player;
    g_fake_local_player_ent = &g_ents[0];

    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_set_engine(&g_fake_script_eng);
    sh_script_player_register();
    sh_script_api_register();
    sh_script_net_set_engine(&g_fake_net_eng);
    sh_script_net_register();
    sh_script_net_peer_register();
    sh_script_api_add_rows(k_test_rows, sizeof k_test_rows / sizeof k_test_rows[0]);
}

static int local_camera_calls;
static int f_local_camera(uint32_t spawn_id, int activate)
{
    CHECK(spawn_id == 0x0100ABCDu);
    CHECK(activate == (local_camera_calls == 0));
    local_camera_calls++;
    return 1;
}

static void test_solo_and_coop_routing(void)
{
    setup_fake_env();

    /* ---- Solo mode: host=1, mp=0, peers=1 ---- */
    g_fake_is_host = 1; g_fake_is_mp = 0; g_fake_peer_count = 1; g_fake_local_peer = -1;
    g_fake_now_ms = 1000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "assert(net.is_host() == true)\n"
        "assert(net.is_multiplayer() == false)\n"
        "assert(net.peer_count() == 1)\n"
        "assert(net.local_peer() == -1)\n"
        "assert(net.show_message(nil, 'Solo Hello', 2) == true)\n"
        "assert(net.show_message('remote', 'Skip In Solo') == true)\n"
        "assert(net.play_sound('all', 5, 100, 1) == true)\n"
    ));
    /* Expect 2 local deliveries (mask=0) and 0 wire sends for 'remote' in solo. */
    CHECK(g_nsends == 2);
    CHECK(g_sends[0].msg_id == SH_NET_MSG_SNAP_MESSAGE && g_sends[0].also_local == 1 && g_sends[0].peer_mask == 0);
    CHECK(g_sends[1].msg_id == SH_NET_MSG_PLAY_SOUND   && g_sends[1].also_local == 1 && g_sends[1].peer_mask == 0);
    sh_script_map_end();

    /* A local camera keeps its full spawn ID and must not be delivered twice. */
    {
        sh_script_net_engine engine = g_fake_net_eng;
        engine.local_camera = f_local_camera;
        sh_script_net_set_engine(&engine);
        clear_sends();
        CHECK(run_lua("api = 1\nassert(net.activate_camera('local',0x0100ABCD))\n"));
        CHECK(local_camera_calls == 1 && g_nsends == 0);
        sh_script_map_end();
        g_fake_is_mp = 1;
        CHECK(run_lua("api = 1\nassert(net.deactivate_camera('all',0x0100ABCD))\n"));
        CHECK(local_camera_calls == 2 && g_nsends == 1);
        CHECK(!g_sends[0].also_local && g_sends[0].peer_mask == 0xFFFFu);
        sh_script_map_end();
        sh_script_net_set_engine(&g_fake_net_eng);
    }

    /* ---- Co-op Host mode: host=1, mp=1, peers=3 ---- */
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3; g_fake_local_peer = -1;
    g_fake_now_ms = 2000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "assert(net.is_host() == true)\n"
        "assert(net.is_multiplayer() == true)\n"
        "assert(net.peer_count() == 3)\n"
        "assert(net.show_message('all', 'All Peers', 1) == true)\n"
        "assert(net.show_message('remote', 'Remote Only', 2) == true)\n"
        "assert(net.show_message('local', 'Host Only', 3) == true)\n"
        "assert(net.show_message(2, 'Peer 2', 4) == true)\n"
        "assert(net.show_message(-1, 'Local Int', 5) == true)\n"
        "assert(net.send_transmission(1, 0x01001234) == true)\n"
        "assert(net.send_codex(nil, 0x01005678) == true)\n"
        "assert(net.stop_sound('remote', 77) == true)\n"
        "assert(net.play_music('all', 900, 2) == true)\n"
        "assert(net.stop_music(0, 900) == true)\n"
        "assert(net.activate_camera(1, 0x0100ABCD) == true)\n"
        "assert(net.deactivate_camera('all', 0x0100ABCD) == true)\n"
        "assert(net.client_hide_show('remote', {11, 22}, {33}) == true)\n"
    ));
    CHECK(g_nsends == 13);
    CHECK(g_sends[0].msg_id == 0x7D && g_sends[0].also_local == 1 && g_sends[0].peer_mask == 0xFFFFu);
    CHECK(g_sends[1].msg_id == 0x7D && g_sends[1].also_local == 0 && g_sends[1].peer_mask == 0xFFFFu);
    CHECK(g_sends[2].msg_id == 0x7D && g_sends[2].also_local == 1 && g_sends[2].peer_mask == 0u);
    CHECK(g_sends[3].msg_id == 0x7D && g_sends[3].also_local == 0 && g_sends[3].peer_mask == (1u << 2));
    CHECK(g_sends[4].msg_id == 0x7D && g_sends[4].also_local == 1 && g_sends[4].peer_mask == 0u);
    CHECK(g_sends[5].msg_id == 0x7E && g_sends[5].len == 3u && g_sends[5].peer_mask == (1u << 1));
    CHECK(g_sends[6].msg_id == 0x7F && g_sends[6].len == 3u && g_sends[6].also_local == 1 && g_sends[6].peer_mask == 0xFFFFu);
    CHECK(g_sends[7].msg_id == 0x81 && g_sends[7].len == 4u && g_sends[7].also_local == 0 && g_sends[7].peer_mask == 0xFFFFu);
    CHECK(g_sends[8].msg_id == 0x82 && g_sends[8].len == 5u && g_sends[8].also_local == 1 && g_sends[8].peer_mask == 0xFFFFu);
    CHECK(g_sends[9].msg_id == 0x83 && g_sends[9].len == 4u && g_sends[9].also_local == 0 && g_sends[9].peer_mask == (1u << 0));
    CHECK(g_sends[10].msg_id == 0x84 && g_sends[10].len == 3u && g_sends[10].peer_mask == (1u << 1));
    CHECK(g_sends[11].msg_id == 0x85 && g_sends[11].len == 3u && g_sends[11].also_local == 1 && g_sends[11].peer_mask == 0xFFFFu);
    CHECK(g_sends[12].msg_id == 0x18 && g_sends[12].len == 20u && g_sends[12].also_local == 0 && g_sends[12].peer_mask == 0xFFFFu);
    sh_script_map_end();

    /* ---- Player handle targeting + entity handle spawn ID ---- */
    clear_sends();
    CHECK(run_lua(
        "api = 1\n"
        "local lp = test_ent(0)\n"
        "local rp = test_ent(1)\n"
        "local cam = test_ent(2)\n"
        "assert(net.player_peer(lp) == -1)\n"
        "assert(net.player_peer(rp) == 1)\n"
        "assert(net.show_message(lp, 'For Host') == true)\n"
        "assert(net.show_message(rp, 'For Peer 1') == true)\n"
        "assert(net.activate_camera(rp, cam) == true)\n"
        "assert(not pcall(net.show_message, cam, 'Bad Target'))\n"
        "assert(not pcall(net.player_peer, cam))\n"
    ));
    CHECK(g_nsends == 3);
    CHECK(g_sends[0].also_local == 1 && g_sends[0].peer_mask == 0u);
    CHECK(g_sends[1].also_local == 0 && g_sends[1].peer_mask == (1u << 1));
    CHECK(g_sends[2].msg_id == 0x84 && g_sends[2].also_local == 0 && g_sends[2].peer_mask == (1u << 1));
    CHECK(g_sends[2].payload[0] == 0xCDu && g_sends[2].payload[1] == 0xABu && g_sends[2].payload[2] == 0x00u);
    sh_script_map_end();

    /* ---- Remote client mode: host=0 refuses server sends cleanly ---- */
    g_fake_is_host = 0; g_fake_is_mp = 1; g_fake_peer_count = 2;
    clear_sends();
    CHECK(run_lua(
        "api = 1\n"
        "assert(net.is_host() == false)\n"
        "assert(net.show_message('all', 'Blocked On Client') == false)\n"
        "assert(net.play_music('all', 1, 0) == false)\n"
    ));
    CHECK(g_nsends == 0);
    sh_script_map_end();

    /* ---- Lua invalid-argument refusals ---- */
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 2;
    clear_sends();
    CHECK(run_lua(
        "api = 1\n"
        "assert(not pcall(net.show_message, 'nobody', 'x'))\n"
        "assert(not pcall(net.show_message, 16, 'x'))\n"
        "assert(not pcall(net.show_message, -2, 'x'))\n"
        "assert(not pcall(net.show_message, 'all', ''))\n"
        "assert(not pcall(net.play_music, 'all', 10, 4))\n"
        "assert(not pcall(net.play_music, 'all', 10, -1))\n"
        "assert(not pcall(net.send_transmission, 'all', 0))\n"
        "assert(not pcall(net.client_hide_show, 'all', {'bad'}, nil))\n"
        "assert(net.client_hide_show('all', nil, nil) == false)\n"
    ));
    CHECK(g_nsends == 0);
    sh_script_map_end();
}

/* ---- 5. Reliable-queue backpressure & map_end teardown ---- */

static void test_backpressure_and_reset(void)
{
    int i, ok = 0, rounds;
    char msg[200];
    memset(msg, 'X', sizeof msg - 1);
    msg[sizeof msg - 1] = '\0';

    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3;
    g_fake_now_ms = 5000;
    g_fake_connected = 0x0007u;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    g_fake_track = 1;
    sh_script_net_set_engine(&g_fake_net_eng);
    sh_script_net_reset();
    clear_sends();

    /* Each message is 199 + 1 + 4 = 204 bytes; a peer's reliable queue counts 205 for it. 19 fit under the 4000-byte
     * limit (19 * 205 = 3895); the 20th and later wait in each peer's local queue (16384 bytes: 80 of them), and the
     * 81st is refused. Nothing is dropped and nothing is sent past the limit. */
    for (i = 0; i < 120; i++)
        if (sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0)) ok++;
    CHECK(ok == 19 + 80);
    CHECK(g_send_calls == 19);
    CHECK(g_last_mask == 0xFFFFu);   /* while every peer had room: one call for the whole mask */
    for (i = 0; i < 3; i++) {
        CHECK(sh_script_net_queued_bytes(i) == 80u * 204u);
        CHECK(g_fake_unacked[i] == 19 * 205);
        CHECK(g_fake_unacked[i] <= (int)SH_NET_UNACKED_LIMIT);
    }
    CHECK(sh_script_net_queued_bytes(3) == 0 && sh_script_net_queued_bytes(NET_TEST_HOST_TARGET) == 0);

    /* Peer 0 acknowledges everything: its queue drains in order, one peer at a time, up to the limit again. */
    g_fake_unacked[0] = 0;
    sh_script_net_drain();
    CHECK(g_send_calls == 19 + 19);
    CHECK(g_last_mask == (1u << 0) && g_last_to_host == 0);
    CHECK(sh_script_net_queued_bytes(0) == 61u * 204u);
    CHECK(sh_script_net_queued_bytes(1) == 80u * 204u);
    CHECK(g_fake_unacked[0] == 19 * 205);

    /* Peer 2 leaves: what it was owed is dropped, not sent. */
    g_fake_connected = 0x0003u;
    sh_script_net_drain();
    CHECK(sh_script_net_queued_bytes(2) == 0);
    CHECK(g_send_calls == 38);

    /* Acknowledgements keep coming: both queues empty with no message lost or reordered. */
    for (rounds = 0; rounds < 16 && (sh_script_net_queued_bytes(0) || sh_script_net_queued_bytes(1)); rounds++) {
        g_fake_unacked[0] = g_fake_unacked[1] = 0;
        sh_script_net_drain();
    }
    CHECK(sh_script_net_queued_bytes(0) == 0 && sh_script_net_queued_bytes(1) == 0);
    CHECK(g_send_calls == 38 + 61 + 80);   /* peer 0's remaining 61 and peer 1's 80, each on its own */

    /* With room everywhere, one call for the whole mask again (local delivery with it). */
    g_fake_unacked[0] = g_fake_unacked[1] = 0;
    clear_sends();
    CHECK(sh_script_net_broadcast_message(0xFFFFu, 1, msg, 0) == 1);
    CHECK(g_nsends == 1 && g_sends[0].peer_mask == 0xFFFFu && g_sends[0].also_local == 1);

    /* A full peer with a local copy wanted: the local copy is not held back. */
    g_fake_unacked[1] = 3990;
    clear_sends();
    CHECK(sh_script_net_broadcast_message(0xFFFFu, 1, msg, 0) == 1);
    CHECK(g_nsends == 1 && g_sends[0].also_local == 1 && g_sends[0].peer_mask == (1u << 0));
    CHECK(sh_script_net_queued_bytes(1) == 204u);

    /* Saturate again, then sh_script_map_end() (the registered closer) frees every held message. */
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    while (sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0)) {}
    CHECK(sh_script_net_queued_bytes(0) > 0);
    sh_script_map_end();
    CHECK(sh_script_net_queued_bytes(0) == 0 && sh_script_net_queued_bytes(1) == 0);

    /* Without the engine's counter (no peer_unacked), sends go straight out as before. */
    /* Message-count backpressure: idReliableQueue::Append also drops on count == capacity (63), so reaching half
     * capacity clamps the effective unacked load to SH_NET_UNACKED_LIMIT even when byte count is tiny. */
    CHECK(sh_script_net_effective_unacked(200, 7, 63) == 200);
    CHECK(sh_script_net_effective_unacked(200, 8, 63) == (int)SH_NET_UNACKED_LIMIT);
    CHECK(sh_script_net_effective_unacked(4500, 31, 63) == 4500);
    CHECK(sh_script_net_effective_unacked(-5, 0, 63) == 0);
    CHECK(sh_script_net_effective_unacked(500, 100, 0) == (int)SH_NET_UNACKED_LIMIT);

    g_fake_track = 0;
    g_fake_connected = 0xFFFFu;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
}

/* ---- 6. M3: 0x32 custom binary codec roundtrip, limits & malformed rejection ---- */

static void test_custom_packet_codec(void)
{
    lua_State *L = luaL_newstate();
    uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET + 32];
    size_t len = 0;
    char err[128];
    sh_net_custom_hdr hdr;
    CHECK(L != NULL);
    if (!L) return;

    /* 6a. Scalars: nil, false, true, double, string, vec3 */
    lua_pushnil(L);
    CHECK(sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "AbCd1234", "chan/nil", pkt, sizeof pkt, &len, err, sizeof err));
    CHECK(pkt[0] == 'S' && pkt[1] == 'H' && pkt[2] == 1 && pkt[3] == SH_NET_SUBOP_MSG);
    CHECK(sh_net_custom_decode_lua(L, pkt, len, &hdr));
    CHECK(!strcmp(hdr.salt, "abcd1234") && !strcmp(hdr.channel, "chan/nil") && lua_isnil(L, -1));
    lua_settop(L, 0);

    lua_pushboolean(L, 1);
    CHECK(sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "b", pkt, sizeof pkt, &len, err, sizeof err));
    CHECK(sh_net_custom_decode_lua(L, pkt, len, &hdr) && lua_isboolean(L, -1) && lua_toboolean(L, -1) == 1);
    lua_settop(L, 0);

    lua_pushnumber(L, -12345.625);
    CHECK(sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "num", pkt, sizeof pkt, &len, err, sizeof err));
    CHECK(sh_net_custom_decode_lua(L, pkt, len, &hdr) && lua_type(L, -1) == LUA_TNUMBER && lua_tonumber(L, -1) == -12345.625);
    lua_settop(L, 0);

    /* Exact 512-byte string allowed; 513-byte string refused */
    {
        char s512[513], s513[514];
        memset(s512, 'Z', 512); s512[512] = 0;
        memset(s513, 'Q', 513); s513[513] = 0;
        lua_pushlstring(L, s512, 512);
        CHECK(sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "str", pkt, sizeof pkt, &len, err, sizeof err));
        CHECK(sh_net_custom_decode_lua(L, pkt, len, &hdr) && lua_type(L, -1) == LUA_TSTRING && lua_rawlen(L, -1) == 512);
        lua_settop(L, 0);

        lua_pushlstring(L, s513, 513);
        CHECK(!sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "str", pkt, sizeof pkt, &len, err, sizeof err));
        lua_settop(L, 0);
    }

    /* vec3 compact encoding (SH_NET_TAG_VEC3) */
    lua_newtable(L);
    lua_pushnumber(L, 1.5);   lua_setfield(L, -2, "x");
    lua_pushnumber(L, -2.25); lua_setfield(L, -2, "y");
    lua_pushnumber(L, 3.75);  lua_setfield(L, -2, "z");
    CHECK(sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "pos", pkt, sizeof pkt, &len, err, sizeof err));
    CHECK(sh_net_custom_parse_header(pkt, len, &hdr));
    CHECK(pkt[hdr.payload_off] == SH_NET_TAG_VEC3);
    CHECK(sh_net_custom_decode_lua(L, pkt, len, &hdr) && lua_istable(L, -1));
    lua_getfield(L, -1, "x"); CHECK(lua_tonumber(L, -1) == 1.5);   lua_pop(L, 1);
    lua_getfield(L, -1, "y"); CHECK(lua_tonumber(L, -1) == -2.25); lua_pop(L, 1);
    lua_getfield(L, -1, "z"); CHECK(lua_tonumber(L, -1) == 3.75);  lua_pop(L, 1);
    lua_settop(L, 0);

    /* 6b. Nested table depth 4 allowed; depth 5 refused */
    lua_newtable(L); /* d1 */
    lua_newtable(L); /* d2 */
    lua_newtable(L); /* d3 */
    lua_newtable(L); /* d4 */
    lua_pushinteger(L, 99); lua_setfield(L, -2, "leaf");
    lua_setfield(L, -2, "d4");
    lua_setfield(L, -2, "d3");
    lua_setfield(L, -2, "d2");
    CHECK(sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "nested4", pkt, sizeof pkt, &len, err, sizeof err));
    CHECK(sh_net_custom_decode_lua(L, pkt, len, &hdr) && lua_istable(L, -1));
    lua_getfield(L, -1, "d2"); lua_getfield(L, -1, "d3"); lua_getfield(L, -1, "d4"); lua_getfield(L, -1, "leaf");
    CHECK(lua_tointeger(L, -1) == 99);
    lua_settop(L, 0);

    lua_newtable(L); /* d1 */
    lua_newtable(L); /* d2 */
    lua_newtable(L); /* d3 */
    lua_newtable(L); /* d4 */
    lua_newtable(L); /* d5 -> refused! */
    lua_setfield(L, -2, "d5");
    lua_setfield(L, -2, "d4");
    lua_setfield(L, -2, "d3");
    lua_setfield(L, -2, "d2");
    CHECK(!sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "nested5", pkt, sizeof pkt, &len, err, sizeof err));
    lua_settop(L, 0);

    /* 6c. >1024-byte total packet refused cleanly */
    {
        char chunk[400];
        memset(chunk, 'M', sizeof chunk - 1);
        chunk[sizeof chunk - 1] = 0;
        lua_newtable(L);
        lua_pushstring(L, chunk); lua_rawseti(L, -2, 1);
        lua_pushstring(L, chunk); lua_rawseti(L, -2, 2);
        lua_pushstring(L, chunk); lua_rawseti(L, -2, 3);
        CHECK(!sh_net_custom_encode_lua(L, -1, SH_NET_SUBOP_MSG, "abcd1234", "big", pkt, sizeof pkt, &len, err, sizeof err));
        lua_settop(L, 0);
    }

    /* 6d. Malformed & truncated packets rejected safely without crash */
    {
        static const uint8_t bad_magic[]  = { 'X', 'H', 1, 1, 1, 'a', 1, 'c', SH_NET_TAG_NIL };
        static const uint8_t bad_ver[]    = { 'S', 'H', 2, 1, 1, 'a', 1, 'c', SH_NET_TAG_NIL };
        static const uint8_t bad_subop[]  = { 'S', 'H', 1, 9, 1, 'a', 1, 'c', SH_NET_TAG_NIL };
        static const uint8_t zero_salt[]  = { 'S', 'H', 1, 1, 0, 1, 'c', SH_NET_TAG_NIL };
        static const uint8_t zero_chan[]  = { 'S', 'H', 1, 1, 1, 'a', 0, SH_NET_TAG_NIL };
        static const uint8_t trunc_num[]  = { 'S', 'H', 1, 1, 1, 'a', 1, 'c', SH_NET_TAG_NUMBER, 1, 2, 3 };
        static const uint8_t trunc_str[]  = { 'S', 'H', 1, 1, 1, 'a', 1, 'c', SH_NET_TAG_STRING, 10, 0, 'A', 'B' };
        static const uint8_t bad_tag[]    = { 'S', 'H', 1, 1, 1, 'a', 1, 'c', 0x7F };
        static const uint8_t trailing[]   = { 'S', 'H', 1, 1, 1, 'a', 1, 'c', SH_NET_TAG_NIL, 0xFF };
        CHECK(!sh_net_custom_decode_lua(L, bad_magic, sizeof bad_magic, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, bad_ver, sizeof bad_ver, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, bad_subop, sizeof bad_subop, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, zero_salt, sizeof zero_salt, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, zero_chan, sizeof zero_chan, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, trunc_num, sizeof trunc_num, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, trunc_str, sizeof trunc_str, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, bad_tag, sizeof bad_tag, &hdr));
        CHECK(!sh_net_custom_decode_lua(L, trailing, sizeof trailing, &hdr));
        CHECK(!sh_script_net_receive_raw(1, trunc_str, sizeof trunc_str));
        CHECK(!sh_script_net_receive_raw(1, trailing, sizeof trailing));
        CHECK(lua_gettop(L) == 0);
    }

    lua_close(L);
}

/* ---- 7. M3: net.send + HandleReliableMsg(0x32) -> net.on + :remove() + mod-salt isolation ---- */

static void test_custom_send_on_and_isolation(void)
{
    sh_script_mod_desc mods[2] = {
        { "moda1111", "Mod A" },
        { "modb2222", "Mod B" }
    };
    uint8_t wire[SH_NET_CUSTOM_MAX_PACKET + 1];
    sh_net_bitmsg bmsg;

    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3; g_fake_local_peer = -1;
    g_fake_now_ms = 10000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    g_src_mod_a =
        "api = 1\n"
        "local h\n"
        "h = net.on('ping', function(peer, payload, ch)\n"
        "    test_trace('A:' .. tostring(peer) .. ':' .. ch .. ':' .. tostring(payload.msg) .. ':' .. tostring(payload.pos.x))\n"
        "    if payload.once then assert(h:remove() and h:remove()) end\n"
        "end)\n"
        "assert(net.send(1, 'ping', { msg = 'hello_peer1', pos = { x = 3, y = 4, z = 5 }, once = true }) == true)\n"
        "assert(net.send('local', 'ping', { msg = 'loop', pos = { x = 7, y = 8, z = 9 } }) == true)\n";

    g_src_mod_b =
        "api = 1\n"
        "net.on('ping', function(peer, payload, ch)\n"
        "    test_trace('B:' .. tostring(peer) .. ':' .. ch .. ':' .. tostring(payload))\n"
        "end)\n";

    CHECK(sh_script_map_start(mods, 2, &g_src, 1, 0.0) == 2);
    /* Mod A sent 1 wire packet to peer 1 and 1 local loopback (delivered to A only, NEVER B!). */
    CHECK(g_ncustoms == 1);
    CHECK(g_customs[0].to_host == 0 && g_customs[0].peer_mask == (1u << 1));
    CHECK(!strcmp(g_trace_buf, "A:-1:ping:loop:7.0|"));

    /* Simulate HandleReliableMsg(0x32) receiving Mod A's wire packet from peer 1:
     * must fire Mod A's handler (which calls h:remove()), and MUST NOT reach Mod B! */
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, g_customs[0].pkt, g_customs[0].len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire;
    bmsg.cur_size = (int32_t)(g_customs[0].len + 1u);
    bmsg.max_size = SH_NET_ENGINE_MAX_MSG;

    g_trace_buf[0] = 0;
    CHECK(sh_script_net_handle_reliable_msg(1, &bmsg) == 1);
    CHECK(bmsg.read_count == bmsg.cur_size);
    CHECK(!strcmp(g_trace_buf, "A:1:ping:hello_peer1:3.0|"));

    /* Delivering the same packet again after h:remove() must NOT fire Mod A or Mod B. */
    bmsg.read_count = 0;
    g_trace_buf[0] = 0;
    CHECK(sh_script_net_handle_reliable_msg(1, &bmsg) == 1);
    CHECK(g_trace_buf[0] == '\0');

    /* Non-0x32 wire byte (e.g. 0x05 lobby msg) must return 0 and leave read_count untouched. */
    {
        uint8_t other[8] = { 0x05, 'S', 'H', 1, 1, 'a', 1, 'c' };
        memset(&bmsg, 0, sizeof bmsg);
        bmsg.read_data = other;
        bmsg.cur_size = sizeof other;
        CHECK(sh_script_net_handle_reliable_msg(1, &bmsg) == 0);
        CHECK(bmsg.read_count == 0);
    }

    sh_script_map_end();
    g_src_mod_a = g_src_mod_b = NULL;
}

/* ---- 8. M3: net.set_var -> VAR_SET -> client net.var + net.on_var + VAR_SYNC ---- */

static void test_replicated_vars_and_sync(void)
{
    uint8_t captured_var_set[SH_NET_CUSTOM_MAX_PACKET];
    size_t  captured_var_set_len = 0;
    uint8_t captured_var_nil[SH_NET_CUSTOM_MAX_PACKET];
    size_t  captured_var_nil_len = 0;
    uint8_t captured_sync[SH_NET_CUSTOM_MAX_PACKET];
    size_t  captured_sync_len = 0;
    uint8_t wire[SH_NET_CUSTOM_MAX_PACKET + 1];
    sh_net_bitmsg bmsg;

    /* 8a. Host calls net.set_var: caches locally, fires host net.on_var, broadcasts VAR_SET. */
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = -1;
    g_fake_now_ms = 20000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "local vh = net.on_var('wave', function(val, k)\n"
        "    test_trace('H:' .. k .. '=' .. tostring(val and val.num or 'nil'))\n"
        "end)\n"
        "assert(net.var('wave') == nil)\n"
        "assert(net.set_var('wave', { num = 3, boss = true }) == true)\n"
        "assert(net.var('wave').num == 3)\n"
        "assert(net.var('wave').boss == true)\n"
        "assert(net.set_var('score', 420) == true)\n"
        "assert(net.set_var('wave', nil) == true)\n"
        "assert(net.var('wave') == nil)\n"
        "vh:remove()\n"
    ));
    CHECK(g_ncustoms == 3);
    CHECK(g_customs[0].pkt[3] == SH_NET_SUBOP_VAR_SET);
    CHECK(g_customs[2].pkt[3] == SH_NET_SUBOP_VAR_SET);
    CHECK(!strcmp(g_trace_buf, "H:wave=3|H:wave=nil|"));
    captured_var_set_len = g_customs[0].len;
    memcpy(captured_var_set, g_customs[0].pkt, captured_var_set_len);
    captured_var_nil_len = g_customs[2].len;
    memcpy(captured_var_nil, g_customs[2].pkt, captured_var_nil_len);

    /* Pack VAR_SYNC for joiner (should contain 'score' = 420 since 'wave' was cleared). */
    clear_sends();
    CHECK(sh_script_net_sync_vars("nettest", (uint16_t)(1u << 1)) == 1);
    CHECK(g_ncustoms == 1 && g_customs[0].pkt[3] == SH_NET_SUBOP_VAR_SYNC);
    captured_sync_len = g_customs[0].len;
    memcpy(captured_sync, g_customs[0].pkt, captured_sync_len);
    /* The host owns its variables: a peer's VAR_SET or VAR_SYNC changes nothing on it. */
    CHECK(sh_script_net_receive_raw(1, captured_var_set, captured_var_set_len) == 0);
    CHECK(sh_script_net_receive_raw(1, captured_sync, captured_sync_len) == 0);
    sh_script_map_end();

    /* 8b. Fresh client receives VAR_SET, VAR_SYNC, and VAR_SET(nil) via HandleReliableMsg(0x32). */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_fake_is_host = 0; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = 1;
    g_fake_now_ms = 21000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "assert(net.realm() == 'client')\n"
        "assert(net.is_client() == true)\n"
        "net.on_var('wave', function(val, k)\n"
        "    test_trace('C:' .. k .. '=' .. tostring(val and val.num or 'nil') .. ':' .. tostring(net.var('wave') and net.var('wave').boss or 'nil'))\n"
        "end)\n"
        "net.on_var('score', function(val, k)\n"
        "    test_trace('C:' .. k .. '=' .. tostring(val) .. ':' .. tostring(net.var('score')))\n"
        "end)\n"
    ));

    /* Another peer (2) sending the same VAR_SET or VAR_SYNC is not the host (peer 0): ignored, and still consumed. */
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, captured_var_set, captured_var_set_len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(captured_var_set_len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(2, &bmsg) == 1);
    CHECK(sh_script_net_receive_raw(2, captured_sync, captured_sync_len) == 0);
    CHECK(g_trace_buf[0] == '\0');

    /* Deliver VAR_SET(wave = {num=3, boss=true}) */
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, captured_var_set, captured_var_set_len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(captured_var_set_len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(0, &bmsg) == 1);

    /* Deliver VAR_SYNC(score = 420) */
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, captured_sync, captured_sync_len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(captured_sync_len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(0, &bmsg) == 1);

    /* Deliver VAR_SET(wave = nil) */
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, captured_var_nil, captured_var_nil_len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(captured_var_nil_len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(0, &bmsg) == 1);

    CHECK(!strcmp(g_trace_buf, "C:wave=3:true|C:score=420:420|C:wave=nil:nil|"));

    /* Verify map_end teardown wipes var cache completely. */
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1;
    CHECK(run_lua("api = 1\nassert(net.var('score') == nil)\nassert(net.var('wave') == nil)\n"));
    sh_script_map_end();
}

/* ---- 9. M2: Client presentation realm enforcement ---- */

static void test_m2_client_realm_enforcement(void)
{
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_fake_is_host = 0; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = 1;
    g_fake_now_ms = 30000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "assert(net.realm() == 'client')\n"
        "assert(net.is_client() == true)\n"
        "assert(net.is_host() == false)\n"
        "-- Allowed on client: client hooks, shared hooks, net.on/send/get_var/on_var, read-only queries\n"
        "on.map_start(function() end)\n"
        "on.map_end(function() end)\n"
        "on.camera('c', function() end)\n"
        "on.hud_paint('h', function() end)\n"
        "on.player_anim('a', function() end)\n"
        "on.before_player_input('i', function() end)\n"
        "on.add('hud_paint', 'h2', function() end)\n"
        "on.unhook('hud_paint', 'h2')\n"
        "local h = net.on('hud_sync', function() end)\n"
        "h:remove()\n"
        "assert(net.send(nil, 'client_ready', { ok = true }) == true)\n"
        "assert(net.send('host', 'client_ping', 123) == true)\n"
        "assert(net.var('missing') == nil)\n"
        "local ps = player.all()\n"
        "assert(#ps == 2)\n"
        "local pos = ps[1]:position()\n"
        "assert(pos.x == 10 and pos.y == 20 and pos.z == 30)\n"
        "assert(game.difficulty() == 2)\n"
        "-- Client net.send rejects peer indices (must target host)\n"
        "assert(not pcall(net.send, 1, 'bad', 1))\n"
        "-- Imperative server mutations MUST still fail with exact one-sentence realm error\n"
        "local function expect_host_only(name, fn)\n"
        "    local ok, err = pcall(fn)\n"
        "    assert(not ok, 'expected failure for ' .. name)\n"
        "    local want = '\"' .. name .. '\" runs on the host; this peer is a client'\n"
        "    assert(string.find(tostring(err), want, 1, true), 'bad error for ' .. name .. ': ' .. tostring(err))\n"
        "end\n"
        "expect_host_only('net.show_message', function() net.show_message('all', 'nope') end)\n"
        "expect_host_only('net.set_var', function() net.set_var('k', 1) end)\n"
        "expect_host_only('entity.spawn', function() entity.spawn('ai/imp', {x=0,y=0,z=0}) end)\n"
        "expect_host_only('set_position', function() ps[1]:set_position({x=1,y=2,z=3}) end)\n"
        "expect_host_only('set_health', function() ps[1]:set_health(50) end)\n"
        "expect_host_only('game.set_time_scale', function() game.set_time_scale(0.5) end)\n"
        "-- Load-time declarative & server hook registrations MUST no-op harmlessly without killing the client VM\n"
        "on.spawn('ai/imp', function() error('server hook must never fire on client') end)\n"
        "on.think('ai/imp', function() error('server hook must never fire on client') end)\n"
        "on.before_damage('bd', function() error('server hook must never fire on client') end)\n"
        "on.player_move('pm', function() error('server hook must never fire on client') end)\n"
        "on.before_weapon_holster('wh', function() error('server hook must never fire on client') end)\n"
        "on.weapon_deploy('wd', function() error('server hook must never fire on client') end)\n"
        "on.weapon_fire('wf', function() error('server hook must never fire on client') end)\n"
        "on.add('before_damage', 'bd2', function() end)\n"
        "on.unhook('before_damage', 'bd2')\n"
        "local eb = on.enemy('ai/imp')\n"
        "assert(type(eb) == 'table')\n"
        "eb.spawn('ai/imp', function() end)\n"
        "local enemy_kit = require('enemy')\n"
        "enemy_kit.bind('ai/imp', {\n"
        "    client = {bind = function(def) test_trace('PRESENT:' .. def) end},\n"
        "    bind = function(def) test_trace('EBIND:' .. tostring(def)) end,\n"
        "    spawn = function() end, think = function() end, damage = function() end,\n"
        "    death = function() end, remove = function() end, pain = function() end,\n"
        "    projectile = function() end, frame = function() end,\n"
        "})\n"
        "on.input('node', function() end)\n"
        "on.signal('ai_killed', function() end)\n"
        "expect_host_only('fsm.condition', function() fsm.condition('C', function() return true end) end)\n"
        "expect_host_only('fsm.snippet', function() fsm.snippet('SN', function() end) end)\n"
        "expect_host_only('fsm.transition', function() fsm.transition('TR', function() return false end) end)\n"
        "expect_host_only('fsm.state', function() fsm.state('ST', { enter = function() end, update = function() end, exit = function() end }) end)\n"
    ));
    CHECK(sh_script_status("nettest") == SH_SCRIPT_RUNNING);
    CHECK(!strstr(g_trace_buf, "EBIND:ai/imp|") && strstr(g_trace_buf, "PRESENT:ai/imp|"));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_MOVE));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_WEAPON_HOLSTER));
    /* Client sent 2 custom 0x32 packets directly to host. */
    CHECK(g_ncustoms == 2);
    CHECK(g_customs[0].to_host == 1 && g_customs[1].to_host == 1);

    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

/* ---- 10. M3: Per-peer backpressure isolation, a client's sends to its host, & map_end teardown ---- */

static void test_per_peer_backpressure_and_teardown(void)
{
    size_t len;
    int to_one = 0, to_two = 0, i;
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3; g_fake_local_peer = -1;
    g_fake_now_ms = 40000;
    g_fake_connected = 0x0007u;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    g_fake_track = 1;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "local big = string.rep('A', 480)\n"
        "-- Peer 1 fills its reliable queue; every send is still taken (sent or held in order)\n"
        "for i = 1, 12 do\n"
        "    assert(net.send(1, 'bulk', big) == true)\n"
        "end\n"
        "-- Peer 2's queue is its own: it goes out at once\n"
        "assert(net.send(2, 'bulk', big) == true)\n"
        "-- A broadcast goes out now to the peers with room and waits for peer 1\n"
        "assert(net.send(nil, 'bulk', big) == true)\n"
    ));
    len = g_customs[0].len;
    for (i = 0; i < g_ncustoms; i++) {
        if (g_customs[i].peer_mask == (1u << 1)) to_one++;
        if (g_customs[i].peer_mask == (1u << 2)) to_two++;
    }
    CHECK(len > 480 && len < 600);
    CHECK(to_one == (int)(SH_NET_UNACKED_LIMIT / (len + 1)));
    CHECK(to_two == 1);
    CHECK(g_last_mask == ((1u << 0) | (1u << 2)));
    CHECK(sh_script_net_queued_bytes(1) == (uint32_t)((12 - to_one + 1) * len));
    CHECK(sh_script_net_queued_bytes(2) == 0 && sh_script_net_queued_bytes(0) == 0);
    CHECK(g_fake_unacked[1] <= (int)SH_NET_UNACKED_LIMIT);

    /* The pump drains what peer 1 acknowledged. */
    g_fake_unacked[1] = 0;
    sh_script_net_pump();
    CHECK(sh_script_net_queued_bytes(1) == 0);

    /* Map end clears listeners, vars, the rx state and every held message. */
    g_fake_unacked[1] = 4000;
    CHECK(run_lua("api = 1\nassert(net.send(1, 'bulk', string.rep('C', 480)) == true)\n"));
    CHECK(sh_script_net_queued_bytes(1) > 0);
    sh_script_map_end();
    CHECK(sh_script_net_queued_bytes(1) == 0);
    CHECK(sh_script_bytes_in_use() == 0);

    /* A client's sends go to its host's peer under the same limit. */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_fake_is_host = 0; g_fake_host_peer = 0; g_fake_local_peer = 1;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    g_fake_unacked[0] = 3990;
    clear_sends();
    CHECK(run_lua("api = 1\nassert(net.send('host', 'ping', 1) == true)\n"));
    CHECK(g_send_calls == 0 && sh_script_net_queued_bytes(NET_TEST_HOST_TARGET) > 0);
    g_fake_unacked[0] = 0;
    sh_script_net_drain();
    CHECK(g_send_calls == 1 && g_last_to_host == 1 && sh_script_net_queued_bytes(NET_TEST_HOST_TARGET) == 0);
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_local_peer = -1;
    g_fake_track = 0;
    g_fake_connected = 0xFFFFu;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
}

/* ---- 11. Receive cap: 16 KiB per second per sending peer ---- */

static void test_receive_cap(void)
{
    uint8_t wire[SH_NET_CUSTOM_MAX_PACKET + 1];
    sh_net_bitmsg bmsg;
    size_t len;
    int delivered, i, budget;

    g_fake_now_ms = 50000;
    sh_script_net_reset();
    /* The admission alone. */
    CHECK(sh_script_net_rx_admit(3, 10000) == 1);
    CHECK(sh_script_net_rx_admit(3, 6384) == 1);
    CHECK(sh_script_net_rx_admit(3, 1) == 0);
    CHECK(sh_script_net_rx_admit(4, 1000) == 1);    /* another peer's budget is its own */
    CHECK(sh_script_net_rx_admit(-1, 100000) == 1); /* local loopback is not a network sender */
    g_fake_now_ms += SH_NET_RX_WINDOW_MS - 1;
    CHECK(sh_script_net_rx_admit(3, 1) == 0);
    g_fake_now_ms += 1;
    CHECK(sh_script_net_rx_admit(3, 16384) == 1);

    /* Through the receive path: a mod's listener hears a flooding peer only up to the cap. */
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3;
    g_fake_now_ms = 60000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        "n = 0\n"
        "net.on('flood', function(peer) test_trace(tostring(peer)) end)\n"
        "assert(net.send(1, 'flood', string.rep('F', 400)) == true)\n"
    ));
    CHECK(g_ncustoms == 1);
    len = g_customs[0].len;
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, g_customs[0].pkt, len);
    budget = (int)(SH_NET_RX_BUDGET_BYTES / (len + 1));
    for (i = 0; i < budget + 5; i++) {
        memset(&bmsg, 0, sizeof bmsg);
        bmsg.read_data = wire; bmsg.cur_size = (int32_t)(len + 1u);
        CHECK(sh_script_net_handle_reliable_msg(1, &bmsg) == 1);   /* consumed either way */
        CHECK(bmsg.read_count == bmsg.cur_size);
    }
    delivered = 0;
    for (i = 0; g_trace_buf[i]; i++) if (g_trace_buf[i] == '|') delivered++;
    CHECK(delivered == budget);
    /* Peer 2 is not limited by peer 1's flood; peer 1 is heard again in the next second. */
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(2, &bmsg) == 1);
    g_fake_now_ms += SH_NET_RX_WINDOW_MS;
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(1, &bmsg) == 1);
    delivered = 0;
    for (i = 0; g_trace_buf[i]; i++) if (g_trace_buf[i] == '|') delivered++;
    CHECK(delivered == budget + 2);
    sh_script_map_end();
}

/* ---- 12. The product's control frames (scope 0 of 0x32) ---- */

static int g_product_sender = -9, g_product_calls = 0;
static uint8_t g_product_body[64];
static size_t g_product_len = 0;
static void product_rx(int sender, const uint8_t *body, size_t len)
{
    g_product_calls++;
    g_product_sender = sender;
    g_product_len = len < sizeof g_product_body ? len : sizeof g_product_body;
    memcpy(g_product_body, body, g_product_len);
}

static void test_product_frames(void)
{
    uint8_t frame[64], wire[65];
    const uint8_t body[3] = { 0x01, 0x01, 0x01 };
    const uint8_t *got;
    size_t n, blen;
    sh_net_bitmsg bmsg;

    /* Build and parse: 'S','H', v1, subop 0x10, scope (salt length) 0, then the body. */
    n = sh_net_product_frame(frame, sizeof frame, body, sizeof body);
    CHECK(n == 8);
    CHECK(frame[0] == 'S' && frame[1] == 'H' && frame[2] == 1 && frame[3] == SH_NET_SUBOP_PRODUCT && frame[4] == 0);
    got = sh_net_product_body(frame, n, &blen);
    CHECK(got == frame + 5 && blen == 3 && !memcmp(got, body, 3));
    CHECK(sh_net_product_frame(frame, 7, body, sizeof body) == 0);                         /* no room */
    CHECK(sh_net_product_frame(frame, sizeof frame, body, 0) == 0);                        /* empty */
    CHECK(sh_net_product_frame(frame, sizeof frame, frame, SH_NET_PRODUCT_MAX_BODY + 1) == 0);
    /* A mod's frame (a salt) or another subop is not the product's, and a mod frame never parses as one. */
    frame[4] = 8;
    CHECK(sh_net_product_body(frame, n, NULL) == NULL);
    frame[4] = 0; frame[3] = SH_NET_SUBOP_MSG;
    CHECK(sh_net_product_body(frame, n, NULL) == NULL);
    { sh_net_custom_hdr hdr; CHECK(sh_net_custom_parse_header(frame, n, &hdr) == 0); }
    frame[3] = SH_NET_SUBOP_PRODUCT;

    /* Received: handed to the product's receiver with its sender, whether or not a script runs. */
    sh_script_map_end();
    g_fake_now_ms = 70000;
    sh_script_net_reset();
    sh_script_net_set_product_receiver(product_rx);
    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, frame, n);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(n + 1u);
    CHECK(sh_script_net_handle_reliable_msg(2, &bmsg) == 1);
    CHECK(g_product_calls == 1 && g_product_sender == 2 && g_product_len == 3 && !memcmp(g_product_body, body, 3));
    /* Without a receiver the frame is still consumed (no mod sees it). */
    sh_script_net_set_product_receiver(NULL);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(n + 1u);
    CHECK(sh_script_net_handle_reliable_msg(2, &bmsg) == 1);
    CHECK(g_product_calls == 1);
}

/* ---- 13. Co-op player.local_player() + net.player_peer client host-entity isolation + scope-0 modifier sync ---- */

static void test_coop_local_player_and_input_mods(void)
{
    uint8_t wire[16];
    uint8_t rmask = 0;
    sh_net_bitmsg bmsg;

    setup_fake_env();

    /* 13a. Host realm: ps[1] is local host (-1), ps[2] is remote peer 1. */
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = -1;
    g_ents[0].is_local = 1; g_ents[0].peer_index = -1;
    g_ents[1].is_local = 0; g_ents[1].peer_index = 1;
    g_fake_local_player_ent = &g_ents[0];
    sh_script_net_reset();

    CHECK(run_lua(
        "api = 1\n"
        "local ps = player.all()\n"
        "assert(#ps == 2)\n"
        "assert(player.local_player() == ps[1])\n"
        "assert(player.local_player() ~= ps[2])\n"
        "assert(net.player_peer(ps[1]) == -1 and net.player_peer(ps[1]) == net.local_peer())\n"
        "assert(net.player_peer(ps[2]) == 1 and net.player_peer(ps[2]) ~= net.local_peer())\n"
    ));
    sh_script_map_end();

    /* 13b. Co-op Client realm: ps[1] is remote Host (mask=0, is_local=0, peer_index=-2),
     * ps[2] is local Client player (is_local=1), and live DOOM's eng_local_peer() returns -1!
     * Remote Host ps[1] MUST return nil (NEVER -1 / net.local_peer()), while ps[2] returns -1!
     * Also verify client VM stays alive when top-level server hooks exist AND net.on fires! */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_fake_is_host = 0; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = -1;
    g_ents[0].is_local = 0; g_ents[0].peer_index = -2;
    g_ents[1].is_local = 1; g_ents[1].peer_index = -1;
    g_fake_local_player_ent = &g_ents[1];
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        "on.spawn('ai/imp', function() end)\n"
        "on.before_weapon_holster('wh', function() return false end)\n"
        "on.enemy('ai/imp').think('ai/imp', function() end)\n"
        "local ok,why=pcall(function() fsm.state('S', { enter = function() end }) end)\n"
        "assert(not ok and why:find('\"fsm.state\" runs on the host; this peer is a client', 1, true))\n"
        "local ps = player.all()\n"
        "assert(#ps == 2)\n"
        "assert(player.local_player() == ps[2])\n"
        "assert(player.local_player() ~= ps[1])\n"
        "assert(net.player_peer(ps[1]) == nil)\n"
        "assert(net.player_peer(ps[1]) ~= net.local_peer())\n"
        "assert(net.player_peer(ps[2]) == net.local_peer())\n"
        "net.on('hud_evt', function(peer, payload)\n"
        "    test_trace('CLI_RX:' .. tostring(player.local_player() == ps[2]) .. ':' .. tostring(payload))\n"
        "end)\n"
    ));
    CHECK(sh_script_status("nettest") == SH_SCRIPT_RUNNING);

    /* Deliver a host->client net.on message to prove the surviving client VM dispatches callbacks! */
    {
        lua_State *tmp = luaL_newstate();
        uint8_t pkt[128];
        size_t plen = 0;
        char err[64];
        lua_pushstring(tmp, "alive");
        CHECK(sh_net_custom_encode_lua(tmp, -1, SH_NET_SUBOP_MSG, "nettest", "hud_evt", pkt, sizeof pkt, &plen, err, sizeof err));
        lua_close(tmp);
        wire[0] = SH_NET_WIRE_CUSTOM;
        memcpy(wire + 1, pkt, plen);
        memset(&bmsg, 0, sizeof bmsg);
        bmsg.read_data = wire; bmsg.cur_size = (int32_t)(plen + 1u);
        CHECK(sh_script_net_handle_reliable_msg(0, &bmsg) == 1);
        CHECK(!strcmp(g_trace_buf, "CLI_RX:true:alive|"));
    }

    /* When local_player has not spawned yet (NULL), player.local_player() returns nil cleanly. */
    g_fake_local_player_ent = NULL;
    CHECK(run_lua("api = 1\nassert(player.local_player() == nil)\n"));

    /* 13c. Scope-0 SH_NET_SUBOP_INPUT_MODS client->host physical modifier wire sync. */
    clear_sends();
    sh_script_net_set_product_receiver(product_rx);
    g_product_calls = 0;
    CHECK(sh_script_net_send_input_mods(SH_NET_MOD_LSHIFT | SH_NET_MOD_RCTRL) == 1);
    CHECK(g_ncustoms == 1 && g_customs[0].to_host == 1 && g_customs[0].len == 6u);
    CHECK(g_customs[0].pkt[0] == 'S' && g_customs[0].pkt[1] == 'H' &&
          g_customs[0].pkt[2] == SH_NET_CUSTOM_VERSION &&
          g_customs[0].pkt[3] == SH_NET_SUBOP_INPUT_MODS &&
          g_customs[0].pkt[4] == 0 &&
          g_customs[0].pkt[5] == (SH_NET_MOD_LSHIFT | SH_NET_MOD_RCTRL));

    {
        sh_mag_message m = { SH_MAG_RELOAD, { 0x01000001u, 2, 3, 0, 0, 6 }, 0, 0 };
        CHECK(sh_script_net_magazine(-1, &m));
        CHECK(g_ncustoms == 2 && g_customs[1].to_host && g_customs[1].len == sizeof m + 5);
        CHECK(!sh_script_net_receive_raw(0, g_customs[1].pkt, g_customs[1].len));
        m.kind = SH_MAG_SET;
        CHECK(!sh_script_net_magazine(1, &m));
    }

    /* Switch to Host realm and receive peer 1's modifier frame via HandleReliableMsg(0x32). */
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1;
    g_ents[0].is_local = 1; g_ents[0].peer_index = -1;
    g_ents[1].is_local = 0; g_ents[1].peer_index = 1;
    g_fake_local_player_ent = &g_ents[0];

    wire[0] = SH_NET_WIRE_CUSTOM;
    memcpy(wire + 1, g_customs[0].pkt, g_customs[0].len);
    memset(&bmsg, 0, sizeof bmsg);
    bmsg.read_data = wire; bmsg.cur_size = (int32_t)(g_customs[0].len + 1u);
    CHECK(sh_script_net_handle_reliable_msg(1, &bmsg) == 1);
    CHECK(bmsg.read_count == bmsg.cur_size);
    CHECK(g_product_calls == 0); /* never collides with SH_NET_SUBOP_PRODUCT (modlobby.c) */
    CHECK(sh_script_net_peer_input_mods(1) == (SH_NET_MOD_LSHIFT | SH_NET_MOD_RCTRL));
    CHECK(sh_script_net_peer_input_mods(0) == 0);
    CHECK(sh_script_api_net_remote_input_mods(&g_ents[1], &rmask) == 1 &&
          rmask == (SH_NET_MOD_LSHIFT | SH_NET_MOD_RCTRL));
    CHECK(sh_script_api_net_remote_input_mods(&g_ents[0], &rmask) == 0);

    {
        sh_mag_message m = { SH_MAG_RESULT, { 0x01000001u, 2, 3, 0, 0, 6 }, 6, 0 };
        CHECK(sh_script_net_receive_raw(1, g_customs[1].pkt, g_customs[1].len));
        CHECK(!sh_script_net_receive_raw(1, g_customs[1].pkt, g_customs[1].len - 1));
        CHECK(sh_script_net_magazine(1, &m));
        CHECK(g_ncustoms == 3 && !g_customs[2].to_host && g_customs[2].peer_mask == 2);
        CHECK(!sh_script_net_receive_raw(1, g_customs[2].pkt, g_customs[2].len));
        g_fake_is_host = 0;
        g_fake_host_peer = 0;
        CHECK(!sh_script_net_receive_raw(1, g_customs[2].pkt, g_customs[2].len));
        CHECK(sh_script_net_receive_raw(0, g_customs[2].pkt, g_customs[2].len));
        g_fake_is_host = 1;
    }

    sh_script_net_set_product_receiver(NULL);
    sh_script_net_reset();
    CHECK(sh_script_net_peer_input_mods(1) == 0);
}

/* ---- 14. Typed, directed channels: net.on opts (args, from), CALL frames and the drop lines ---- */

typedef struct delayed_call {
    const uint8_t *bytes;
    size_t len;
} delayed_call;

static DWORD WINAPI receive_off_thread(void *context)
{
    const delayed_call *call = (const delayed_call *)context;
    return sh_script_net_receive_raw(1, call->bytes, call->len);
}

static void queue_for_owner(const uint8_t *bytes, size_t len)
{
    delayed_call call = {bytes, len};
    DWORD accepted = 0;
    HANDLE thread = CreateThread(NULL, 0, receive_off_thread, &call, 0, NULL);
    CHECK(thread != NULL);
    if (!thread) return;
    CHECK(WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
    CHECK(GetExitCodeThread(thread, &accepted) && accepted == 1);
    CloseHandle(thread);
}

static void test_typed_channels(void)
{
    static uint8_t frames[16][SH_NET_CUSTOM_MAX_PACKET];
    size_t lens[16];
    uint8_t bad[SH_NET_CUSTOM_MAX_PACKET];
    int i;

    setup_fake_env();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3; g_fake_local_peer = -1;
    g_fake_now_ms = 100000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;

    CHECK(run_lua(
        "api = 1\n"
        EXPECT_ERR_LUA
        STEP_LUA
        "local cam, pl, loc = test_ent(2), test_ent(1), test_ent(3)\n"
        "net.on('t', function(sender, n, s, e, ch)\n"
        "    test_trace('T:' .. sender .. ':' .. math.type(n) .. n .. ':' .. tostring(s) .. ':' .. tostring(e == cam) .. ':' .. ch)\n"
        "end, { args = { 'integer', 'string?', 'entity?' } })\n"
        "net.on('h', function(sender, v) test_trace('H:' .. sender .. ':' .. tostring(v)) end, { from = 'host' })\n"
        "net.on('c', function(sender, v) test_trace('C:' .. sender .. ':' .. tostring(v)) end, { from = 'client', args = { 'any' } })\n"
        "net.on('u', function(...) local k = select('#', ...); test_trace('U:' .. k .. ':' .. tostring((select(k, ...)))) end)\n"
        "net.on('p', function(sender, p) test_trace('P:' .. tostring(p == pl)) end, { args = { 'player' } })\n"
        "net.on('e', function(sender, e) test_trace('E:' .. tostring(e == cam)) end, { args = { 'entity' } })\n"
        "-- On this machine: the host's own number, from the host\n"
        "assert(net.send('local', 'h', 'me') == true)\n"
        "assert(net.send('local', 'c', 'me') == true)\n"
        "assert(net.send('local', 'u', 'a', 'b') == true)\n"
        "-- To peer 1; the test hands each back as peer 1's\n"
        "assert(net.send(1, 't', 5, 'x', cam) == true)\n"
        "assert(net.send(1, 't', 5.0) == true)\n"
        "assert(net.send(1, 't', 5.5) == true)\n"
        "assert(net.send(1, 't', 'five') == true)\n"
        "assert(net.send(1, 't', 1, 'a', cam, 'extra') == true)\n"
        "assert(net.send(1, 't', 1, nil, nil, nil, nil) == true)\n"
        "assert(net.send(1, 'h', 1) == true)\n"
        "assert(net.send(1, 'c', 2) == true)\n"
        "assert(net.send(1, 'u', 1, 2, 3) == true)\n"
        "assert(net.send(1, 'u') == true)\n"
        "assert(net.send(1, 'p', pl) == true)\n"
        "assert(net.send(1, 'p', cam) == true)\n"
        "assert(net.send(1, 'e', cam) == true)\n"
        "assert(net.send(1, 'u', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16) == true)\n"
        "-- Refusals\n"
        "local many = {}\n"
        "for i = 1, 17 do many[i] = 'any' end\n"
        "expect_err(function() net.on('x', function() end, { args = { 'float' } }) end, '\"net.on\" args[1] is not a type')\n"
        "expect_err(function() net.on('x', function() end, { args = 'integer' }) end, '\"net.on\" args is a list of type names, got string')\n"
        "expect_err(function() net.on('x', function() end, { args = many }) end, '\"net.on\" args lists at most 16 types')\n"
        "expect_err(function() net.on('x', function() end, { from = 'someone' }) end, '\"net.on\" from is \"host\", \"client\" or \"any\"')\n"
        "expect_err(function() net.on('x', function() end, { bogus = 1 }) end, '\"net.on\" has no option \"bogus\"; it takes args and from')\n"
        "expect_err(function() net.on('x', function() end, 5) end, '\"net.on\" options are a table, got number')\n"
        "expect_err(function() net.on('x') end, '\"net.on\" needs a handler function as its second value, got nothing')\n"
        "expect_err(function() net.send(1, 'x', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17) end, '\"net.send\" sends at most 16 values, got 17')\n"
        "expect_err(function() net.send(1, 'x', loc) end, 'payload holds an entity that exists on this machine only (it is not networked)')\n"
        "expect_err(function() net.send(1, 'x', 1, function() end) end, 'payload contains unsupported type function')\n"
        "STEPS = { function() test_trace('G:' .. tostring(net.send(1, 'g', cam))) end }\n"
    ));
    CHECK(!strcmp(g_trace_buf, "H:-1:me|U:4:u|"));
    CHECK(log_has("Warning: net.on \"c\" dropped 1 message: it came from the host and the channel takes clients' only"));
    CHECK(g_ncustoms == 14);
    for (i = 0; i < g_ncustoms && i < 16; i++) {
        CHECK(g_customs[i].to_host == 0 && g_customs[i].peer_mask == (1u << 1));
        memcpy(frames[i], g_customs[i].pkt, g_customs[i].len);
        lens[i] = g_customs[i].len;
    }
    /* Several values are a CALL frame (subop 7, then the count); one or none a MSG frame, for one payload. An entity
     * travels as its net id (the low 24 bits of its spawn id). */
    CHECK(frames[0][3] == SH_NET_SUBOP_CALL && frames[0][14] == 3 && lens[0] == 33u);
    CHECK(frames[0][28] == SH_NET_TAG_ENTITY && frames[0][29] == 0xCDu && frames[0][30] == 0xABu &&
          frames[0][31] == 0 && frames[0][32] == 0);
    CHECK(frames[8][3] == SH_NET_SUBOP_CALL && frames[8][12] == 1 && frames[8][13] == 'u' && frames[8][14] == 3 &&
          lens[8] == 42u);
    CHECK(frames[9][3] == SH_NET_SUBOP_MSG && lens[9] == 15u && frames[9][14] == SH_NET_TAG_NIL);
    CHECK(frames[1][3] == SH_NET_SUBOP_MSG && frames[1][14] == SH_NET_TAG_NUMBER);
    CHECK(frames[13][3] == SH_NET_SUBOP_CALL && frames[13][14] == 16);

    /* Peer 1's messages: each listener takes what fits its types and its `from`; the rest is one log line each
     * (each a second apart here). */
    g_trace_buf[0] = 0;
    for (i = 0; i < 14; i++) {
        g_fake_now_ms += 1000;
        deliver(1, frames[i], lens[i]);
    }
    CHECK(!strcmp(g_trace_buf,
        "T:1:integer5:x:true:t|T:1:integer5:nil:false:t|T:1:integer1:nil:false:t|C:1:2|U:5:u|U:3:u|P:true|E:true|U:18:u|"));
    CHECK(log_has("Warning: net.on \"t\" dropped 1 message: value 1 should be of type integer, got a number\n"));
    CHECK(log_has("Warning: net.on \"t\" dropped 1 message: value 1 should be of type integer, got a string\n"));
    CHECK(log_has("Warning: net.on \"t\" dropped 1 message: it carries 4 values and the channel takes 3\n"));
    CHECK(log_has("Warning: net.on \"h\" dropped 1 message: it came from a client and the channel takes the host's only\n"));
    CHECK(log_has("Warning: net.on \"p\" dropped 1 message: value 1 should be a player, got another entity\n"));

    /* Drops within a second are counted into the next line. */
    g_fake_now_ms += 1000;
    deliver(1, frames[3], lens[3]);
    deliver(1, frames[3], lens[3]);
    g_fake_now_ms += 1000;
    deliver(1, frames[2], lens[2]);
    CHECK(log_has("Warning: net.on \"t\" dropped 2 messages: value 1 should be of type integer, got a number\n"));

    /* An entity that does not exist on this machine: nil for an optional type, a drop for a required one. */
    g_trace_buf[0] = 0;
    g_ents[2].alive = 0;
    g_fake_now_ms += 1000;
    deliver(1, frames[0], lens[0]);
    deliver(1, frames[12], lens[12]);
    CHECK(!strcmp(g_trace_buf, "T:1:integer5:x:false:t|"));
    CHECK(log_has("Warning: net.on \"e\" dropped 1 message: value 1 names an entity that does not exist on this machine\n"));

    /* An entity gone from this machine travels as nil. */
    clear_sends();
    g_trace_buf[0] = 0;
    step(1);
    CHECK(!strcmp(g_trace_buf, "G:true|"));
    CHECK(g_ncustoms == 1 && g_customs[0].pkt[3] == SH_NET_SUBOP_MSG && g_customs[0].len == 15u &&
          g_customs[0].pkt[14] == SH_NET_TAG_NIL);
    g_ents[2].alive = 1;

    /* A CALL frame whose count does not match its values is refused whole. */
    memcpy(bad, frames[8], lens[8]);
    bad[14] = 4;  CHECK(sh_script_net_receive_raw(1, bad, lens[8]) == 0);
    bad[14] = 2;  CHECK(sh_script_net_receive_raw(1, bad, lens[8]) == 0);
    bad[14] = 17; CHECK(sh_script_net_receive_raw(1, bad, lens[8]) == 0);
    g_trace_buf[0] = 0;
    bad[14] = 3;
    CHECK(!sh_script_net_receive_raw(-1, bad, lens[8]));
    CHECK(!sh_script_net_receive_raw(SH_NET_MAX_PEERS, bad, lens[8]));
    CHECK(sh_script_net_receive_raw(1, bad, lens[8]) == 1);
    CHECK(!strcmp(g_trace_buf, "U:5:u|"));

    /* A peer message queued on the network thread cannot cross a role
     * change. A host call cannot survive replacement of that upstream. */
    g_trace_buf[0] = 0;
    queue_for_owner(bad, lens[8]);
    CHECK(!*g_trace_buf);
    g_fake_is_host = 0;
    g_fake_host_peer = 1;
    sh_script_net_pump();
    CHECK(!*g_trace_buf);
    queue_for_owner(bad, lens[8]);
    g_fake_host_peer = 2;
    sh_script_net_pump();
    CHECK(!*g_trace_buf);
    g_fake_host_peer = 1;
    queue_for_owner(bad, lens[8]);
    sh_script_net_pump();
    CHECK(!strcmp(g_trace_buf, "U:5:u|"));
    g_fake_is_host = 1;
    g_fake_host_peer = 0;

    /* The runtime's count of the other machines: the engine's peers less this one. */
    CHECK(sh_script_remote_peers() == 2);
    g_fake_peer_count = 1;
    CHECK(sh_script_remote_peers() == 0);
    g_fake_peer_count = 3;
    CHECK(mod_running());
    sh_script_map_end();
}

/* ---- 15. net.var and net.limits ---- */

static void test_var_and_limits(void)
{
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 0; g_fake_peer_count = 1; g_fake_local_peer = -1;
    g_fake_now_ms = 200000;
    sh_script_net_reset();
    clear_sends();
    CHECK(run_lua(
        "api = 1\n"
        EXPECT_ERR_LUA
        "assert(net.var('score') == nil)\n"
        "assert(net.set_var('score', 7) == true)\n"
        "assert(net.var('score') == 7)\n"
        "expect_err(function() net.get_var('score') end, 'get_var')\n"
        "assert(net.set_var('pos', { x = 1, y = 2, z = 3 }) == true)\n"
        "assert(net.var('pos').y == 2)\n"
        "assert(net.set_var('score', nil) == true and net.var('score') == nil)\n"
        "expect_err(function() net.var() end, '\"net.var\" needs a key string, got nothing')\n"
        "expect_err(function() net.var(5) end, '\"net.var\" needs a key string, got number')\n"
        "expect_err(function() net.var('') end, '\"net.var\" key must be 1..64 bytes')\n"
        "expect_err(function() net.var(string.rep('k', 65)) end, '\"net.var\" key must be 1..64 bytes')\n"
        "local want = { packet = 1024, values = 16, string = 512, table_depth = 4, table_entries = 128, name = 64,\n"
        "    unacked = 4000, engine_queue = 8000, held = 16384, receive = 16384, peers = 16, players = 12,\n"
        "    map_vars = 512, entity_vars = 1024 }\n"
        "local l, n = net.limits(), 0\n"
        "for k, v in pairs(l) do assert(want[k] == v, k); n = n + 1 end\n"
        "assert(n == 14)\n"
        "l.packet = 1\n"
        "assert(net.limits().packet == 1024)\n"
    ));
    CHECK(g_ncustoms == 0);
    CHECK(mod_running());
    sh_script_map_end();
}

/* ---- 16. Entity net vars: set on the host, sent to every peer, read and heard on a client, cleared on removal ---- */

static void test_entity_net_vars(void)
{
    uint8_t set50[SH_NET_CUSTOM_MAX_PACKET], clear_cam[SH_NET_CUSTOM_MAX_PACKET];
    size_t set50_len = 0, clear_len = 0;

    /* 16a. The host. */
    setup_fake_env();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3; g_fake_local_peer = -1;
    g_fake_now_ms = 300000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        EXPECT_ERR_LUA
        STEP_LUA
        "local cam, me, loc = test_ent(2), test_ent(0), test_ent(3)\n"
        "local h = on.net_var(cam, 'hp', function(e, v, k) test_trace('NV:' .. tostring(e == cam) .. ':' .. tostring(v) .. ':' .. k) end)\n"
        "assert(cam:net_var('hp') == nil)\n"
        "assert(cam:set_net_var('hp', 50) == true)\n"
        "assert(cam:net_var('hp') == 50)\n"
        "assert(me:set_net_var('team', 'red') == true)\n"
        "assert(me:net_var('team') == 'red' and cam:net_var('team') == nil)\n"
        "assert(cam:set_net_var('hp', nil) == true and cam:net_var('hp') == nil)\n"
        "assert(cam:set_net_var('hp', 40) == true)\n"
        "h:remove()\n"
        "assert(cam:set_net_var('hp', 41) == true)\n"
        "assert(cam:set_net_var('armor', 3) == true)\n"
        "on.net_var(cam, 'hp', function(e, v) test_trace('NV2:' .. tostring(v)) end)\n"
        "expect_err(function() loc:set_net_var('hp', 1) end, '\"set_net_var\" needs a networked entity; this one exists on this machine only')\n"
        "expect_err(function() loc:net_var('hp') end, '\"net_var\" needs a networked entity; this one exists on this machine only')\n"
        "expect_err(function() on.net_var(loc, 'hp', function() end) end, '\"on.net_var\" needs a networked entity; this one exists on this machine only')\n"
        "expect_err(function() cam:set_net_var(5, 1) end, '\"set_net_var\" needs a key string, got number')\n"
        "expect_err(function() cam:net_var() end, '\"net_var\" needs a key string, got nothing')\n"
        "expect_err(function() on.net_var(cam, 'hp') end, '\"on.net_var\" needs a handler function as its third value, got nothing')\n"
        "expect_err(function() cam:set_net_var('hp', function() end) end, '\"set_net_var\" payload contains unsupported type function')\n"
        "STEPS = {\n"
        "    function() test_trace('S1:' .. tostring(cam:net_var('hp')) .. ':' .. tostring(cam:set_net_var('hp', 1)) .. ':' ..\n"
        "        tostring(on.net_var(cam, 'hp', function() end))) end,\n"
        "    function() test_trace('S2:' .. tostring(cam:net_var('hp')) .. ':' .. tostring(cam:net_var('armor')) .. ':' ..\n"
        "        tostring(me:net_var('team'))) end,\n"
        "}\n"
    ));
    CHECK(!strcmp(g_trace_buf, "NV:true:50:hp|NV:true:nil:hp|NV:true:40:hp|"));
    /* One ENT_SET to every peer per set: the key as its channel, the net id, the value. */
    CHECK(g_ncustoms == 6);
    CHECK(g_customs[0].peer_mask == 0xFFFFu && g_customs[0].to_host == 0 && g_customs[0].len == 28u);
    CHECK(g_customs[0].pkt[3] == SH_NET_SUBOP_ENT_SET && g_customs[0].pkt[12] == 2 && !memcmp(g_customs[0].pkt + 13, "hp", 2));
    CHECK(g_customs[0].pkt[15] == 0xCDu && g_customs[0].pkt[16] == 0xABu && g_customs[0].pkt[17] == 0 &&
          g_customs[0].pkt[18] == 0 && g_customs[0].pkt[19] == SH_NET_TAG_INT);
    CHECK(g_customs[1].pkt[12] == 4 && !memcmp(g_customs[1].pkt + 13, "team", 4) && g_customs[1].pkt[17] == 0x01u &&
          g_customs[1].pkt[18] == 0 && g_customs[1].pkt[19] == 0);
    CHECK(g_customs[2].pkt[19] == SH_NET_TAG_NIL && g_customs[2].len == 20u);
    set50_len = g_customs[0].len;
    memcpy(set50, g_customs[0].pkt, set50_len);

    /* The camera leaves the map: the pump clears its net vars and tells the peers once (one ENT_CLEAR per mod and
     * entity, however many keys it had); its listener hears nothing. */
    clear_sends();
    g_trace_buf[0] = 0;
    g_ents[2].alive = 0;
    g_fake_now_ms += 1000;
    sh_script_net_pump();
    CHECK(g_ncustoms == 1 && g_customs[0].peer_mask == 0xFFFFu && g_customs[0].len == 16u);
    CHECK(g_customs[0].pkt[3] == SH_NET_SUBOP_ENT_CLEAR && !memcmp(g_customs[0].pkt + 5, "nettest", 7) &&
          g_customs[0].pkt[12] == 0xCDu && g_customs[0].pkt[13] == 0xABu && g_customs[0].pkt[14] == 0 &&
          g_customs[0].pkt[15] == 0);
    clear_len = g_customs[0].len;
    memcpy(clear_cam, g_customs[0].pkt, clear_len);
    g_fake_now_ms += 1000;
    sh_script_net_pump();
    CHECK(g_ncustoms == 1);
    CHECK(g_trace_buf[0] == '\0');
    /* A gone handle: no value, no write, no listener. */
    step(1);
    CHECK(!strcmp(g_trace_buf, "S1:nil:false:nil|"));
    g_ents[2].alive = 1;
    g_trace_buf[0] = 0;
    step(1);
    CHECK(!strcmp(g_trace_buf, "S2:nil:nil:red|"));
    /* A peer's ENT_SET or ENT_CLEAR changes nothing on the host. */
    CHECK(sh_script_net_receive_raw(1, set50, set50_len) == 0);
    CHECK(sh_script_net_receive_raw(1, clear_cam, clear_len) == 0);
    CHECK(mod_running());
    sh_script_map_end();

    /* 16b. A client (peer 1; the host is its peer 0). */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_fake_is_host = 0; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = 1; g_fake_host_peer = 0;
    g_fake_now_ms = 310000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        STEP_LUA
        "local cam = test_ent(2)\n"
        "on.net_var(cam, 'hp', function(e, v, k) test_trace('CNV:' .. tostring(e == cam) .. ':' .. tostring(v) .. ':' .. k) end)\n"
        "assert(cam:net_var('hp') == nil)\n"
        "local ok, err = pcall(function() return cam:set_net_var('hp', 5) end)\n"
        "assert(not ok and string.find(tostring(err), '\"set_net_var\" runs on the host; this peer is a client', 1, true), tostring(err))\n"
        "STEPS = {\n"
        "    function() test_trace('S1:' .. tostring(cam:net_var('hp'))) end,\n"
        "    function() test_trace('S2:' .. tostring(cam:net_var('hp'))) end,\n"
        "}\n"
    ));
    /* Only the host writes entity net vars. */
    CHECK(sh_script_net_receive_raw(2, set50, set50_len) == 0);
    CHECK(sh_script_net_receive_raw(2, clear_cam, clear_len) == 0);
    deliver(2, set50, set50_len);
    CHECK(g_trace_buf[0] == '\0');
    deliver(0, set50, set50_len);
    CHECK(!strcmp(g_trace_buf, "CNV:true:50:hp|"));
    step(0);
    CHECK(!strcmp(g_trace_buf, "CNV:true:50:hp|S1:50|"));
    /* The host's ENT_CLEAR: the values go, with no call. */
    deliver(0, clear_cam, clear_len);
    step(0);
    CHECK(!strcmp(g_trace_buf, "CNV:true:50:hp|S1:50|S2:nil|"));
    CHECK(mod_running());
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_local_peer = -1;
}

/* ---- 17. The entity net var cap (every mod together), solo ---- */

static void test_entity_net_var_cap(void)
{
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 0; g_fake_peer_count = 1; g_fake_local_peer = -1;
    g_fake_now_ms = 400000;
    sh_script_net_reset();
    clear_sends();
    CHECK(run_lua(
        "api = 1\n"
        "local cam = test_ent(2)\n"
        "for i = 1, 1024 do assert(cam:set_net_var('k' .. i, i) == true) end\n"
        "local ok, why = cam:set_net_var('k1025', 1)\n"
        "assert(ok == false and why == 'the map holds 1024 entity net vars already', tostring(why))\n"
        "assert(cam:net_var('k1025') == nil)\n"
        "assert(cam:set_net_var('k1', 'again') == true)\n"
        "assert(cam:set_net_var('k2', nil) == true)\n"
        "assert(cam:set_net_var('k1025', 1025) == true)\n"
        "assert(cam:net_var('k1') == 'again' and cam:net_var('k2') == nil and cam:net_var('k1025') == 1025)\n"
        "assert(cam:net_var('k1024') == 1024)\n"
    ));
    CHECK(g_ncustoms == 0);   /* solo: nothing on the wire */
    CHECK(mod_running());
    sh_script_map_end();
}

/* ---- 18. The late joiner's state: SYNC_REQ, VAR_SYNC then ENT_SYNC paced by the peer's queue ---- */

static void test_late_join(void)
{
    static recorded_custom first[NET_TEST_SYNC_LOG];
    int nfirst, i, rounds, before;

    /* 18a. The host holds 42 map variables (two to a frame) and 22 entity net vars (three to a frame). */
    setup_fake_env();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 3; g_fake_local_peer = -1;
    g_fake_now_ms = 500000;
    g_trace_buf[0] = 0;
    g_fake_connected = 0x0007u;
    g_fake_track = 0;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    sh_script_net_reset();
    clear_sends();
    CHECK(run_lua(
        "api = 1\n"
        "local cam = test_ent(2)\n"
        "on.player_join('ordered', function(p) assert(p == test_ent(1)); test_trace('joined') end)\n"
        "for i = 1, 42 do assert(net.set_var('v' .. i, string.rep('x', 396) .. string.format('%04d', i)) == true) end\n"
        "for i = 1, 22 do assert(cam:set_net_var('e' .. i, string.rep('y', 296) .. string.format('%04d', i)) == true) end\n"
    ));

    /* Peer 1 joins without sending a request. What fits now goes (straight out up to the reliable queue's limit, then held locally up to half
     * of the local queue), the rest waits for acknowledgements. */
    clear_sends();
    sync_watch((uint16_t)(1u << 1));
    g_fake_track = 1;
    sh_script_net_player_join(&g_ents[1]);
    CHECK(!g_trace_buf[0]);
    CHECK(sh_script_net_sync_pending(1) == 1);
    CHECK(g_sync_var_pairs > 0 && g_sync_var_pairs < 42 && g_sync_ent_pairs == 0);
    CHECK(g_fake_unacked[1] <= (int)SH_NET_UNACKED_LIMIT);
    CHECK(sh_script_net_queued_bytes(1) > SH_NET_TX_QUEUE_BYTES / 2u &&
          sh_script_net_queued_bytes(1) <= SH_NET_TX_QUEUE_BYTES / 2u + SH_NET_CUSTOM_MAX_PACKET);
    CHECK(sh_script_net_queued_bytes(0) == 0 && sh_script_net_queued_bytes(2) == 0);
    for (rounds = 0; rounds < 64 && (sh_script_net_sync_pending(1) || sh_script_net_queued_bytes(1)); rounds++) {
        g_fake_unacked[1] = 0;
        g_fake_now_ms += 100;
        sh_script_net_pump();
    }
    CHECK(!sh_script_net_sync_pending(1) && sh_script_net_queued_bytes(1) == 0);
    CHECK(g_sync_var_pairs == 42 && g_sync_ent_pairs == 22 && !g_sync_order_bad);
    CHECK(g_sync_frames == 21 + 8);
    CHECK(!strcmp(g_trace_buf, "joined|"));
    nfirst = g_nsync_log;
    memcpy(first, g_sync_log, sizeof first);
    for (i = 0; i < nfirst; i++) CHECK(first[i].peer_mask == (1u << 1));

    /* A repeat within 10 s of the answer is not answered again; after it, it is. */
    before = g_sync_frames;
    g_fake_unacked[1] = 0;
    g_fake_now_ms += 1000;
    deliver(1, k_sync_req, sizeof k_sync_req);
    CHECK(g_sync_frames == before && !sh_script_net_sync_pending(1));
    g_fake_now_ms += 10000;
    sync_watch((uint16_t)(1u << 1));
    deliver(1, k_sync_req, sizeof k_sync_req);
    CHECK(g_sync_frames > 0);
    for (rounds = 0; rounds < 64 && (sh_script_net_sync_pending(1) || sh_script_net_queued_bytes(1)); rounds++) {
        g_fake_unacked[1] = 0;
        g_fake_now_ms += 100;
        sh_script_net_pump();
    }
    CHECK(g_sync_var_pairs == 42 && g_sync_ent_pairs == 22 && !g_sync_order_bad);

    /* A peer that is not connected gets nothing: asked directly, or its request is served after it left. */
    sync_watch((uint16_t)(1u << 5));
    CHECK(sh_script_net_sync_vars("nettest", (uint16_t)(1u << 5)) == 0);
    g_fake_now_ms += 1000;
    deliver(5, k_sync_req, sizeof k_sync_req);
    CHECK(!sh_script_net_sync_pending(5) && g_sync_frames == 0);

    /* A peer that leaves during its state: the job ends and what it was owed is dropped. */
    sync_watch((uint16_t)(1u << 2));
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    g_fake_now_ms += 1000;
    deliver(2, k_sync_req, sizeof k_sync_req);
    CHECK(sh_script_net_sync_pending(2) == 1 && sh_script_net_queued_bytes(2) > 0);
    g_fake_connected = 0x0003u;
    g_fake_now_ms += 100;
    sh_script_net_pump();
    CHECK(!sh_script_net_sync_pending(2) && sh_script_net_queued_bytes(2) == 0);
    CHECK(mod_running());
    sh_script_map_end();
    sync_watch(0);
    g_fake_track = 0;
    g_fake_connected = 0xFFFFu;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);

    /* 18b. A client asks once its scripts run and it knows its host, then hears the host's answer. */
    sh_script_set_realm(SH_API_REALM_CLIENT);
    g_fake_is_host = 0; g_fake_is_mp = 1; g_fake_peer_count = 2; g_fake_local_peer = 1; g_fake_host_peer = -1;
    g_fake_now_ms = 600000;
    sh_script_net_reset();
    clear_sends();
    g_trace_buf[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        STEP_LUA
        "local cam = test_ent(2)\n"
        "net.on_var('v1', function(v, k) test_trace('OV:' .. k .. ':' .. #v) end)\n"
        "on.net_var(cam, 'e1', function(e, v, k) test_trace('ONV:' .. tostring(e == cam) .. ':' .. k .. ':' .. #v) end)\n"
        "STEPS = { function()\n"
        "    local n, m = 0, 0\n"
        "    for i = 1, 42 do\n"
        "        local v = net.var('v' .. i)\n"
        "        if v and #v == 400 and v:sub(-4) == string.format('%04d', i) then n = n + 1 end\n"
        "    end\n"
        "    for i = 1, 22 do\n"
        "        local v = cam:net_var('e' .. i)\n"
        "        if v and #v == 300 and v:sub(-4) == string.format('%04d', i) then m = m + 1 end\n"
        "    end\n"
        "    test_trace('SYNC:' .. n .. ':' .. m)\n"
        "end }\n"
    ));
    sh_script_net_pump();
    CHECK(g_ncustoms == 0);   /* no host yet: nothing asked */
    g_fake_host_peer = 0;
    sh_script_net_pump();
    CHECK(g_ncustoms == 1 && g_customs[0].to_host == 1 && g_customs[0].len == sizeof k_sync_req &&
          !memcmp(g_customs[0].pkt, k_sync_req, sizeof k_sync_req));
    sh_script_net_pump();
    CHECK(g_ncustoms == 1);   /* asked once */
    /* Another peer's state frames are not the host's. */
    CHECK(sh_script_net_receive_raw(2, first[0].pkt, first[0].len) == 0);
    for (i = 0; i < nfirst; i++) {
        g_fake_now_ms += 1000;
        deliver(0, first[i].pkt, first[i].len);
    }
    step(0);
    CHECK(!strcmp(g_trace_buf, "OV:v1:400|ONV:true:e1:300|SYNC:42:22|"));
    CHECK(mod_running());
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_local_peer = -1; g_fake_host_peer = 0;
}

static int skin_requests, skin_changes;
static void receive_skin(int peer, unsigned slot, uint32_t id, const char *key)
{
    if (!key) {
        CHECK(peer == 1);
        skin_requests++;
    } else {
        CHECK(peer == 2 && slot == 3 && id == 37 && !strcmp(key, "praetor"));
        skin_changes++;
    }
}

static int hud_requests, hud_changes;
static void receive_hud(int peer, unsigned slot, uint32_t id, const sh_hud_keys *keys)
{
    if (!keys) { CHECK(peer==1); hud_requests++; return; }
    CHECK(peer==2 && slot==3 && id==37 && !strcmp(keys->value[0],"minimal") &&
          !strcmp(keys->value[1],"dot") && !strcmp(keys->value[2],"default"));
    hud_changes++;
}
static void test_hud_frames(void)
{
    uint8_t ask[] = { 'S','H',SH_NET_CUSTOM_VERSION,SH_NET_SUBOP_HUD,0,255 };
    uint8_t set[] = { 'S','H',SH_NET_CUSTOM_VERSION,SH_NET_SUBOP_HUD,0,3,37,0,0,0,
                      'm','i','n','i','m','a','l',0,'d','o','t',0,'d','e','f','a','u','l','t',0 };
    setup_fake_env();
    sh_script_net_set_hud_receiver(receive_hud);
    g_fake_is_mp = g_fake_is_host = 1;
    g_fake_peer_count=3;
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(sh_script_net_receive_raw(1,ask,sizeof ask));
    CHECK(!sh_script_net_receive_raw(1,set,sizeof set));
    g_fake_is_host = 0;
    g_fake_host_peer = 2;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(!sh_script_net_receive_raw(2,ask,sizeof ask));
    CHECK(!sh_script_net_receive_raw(1,set,sizeof set));
    CHECK(sh_script_net_receive_raw(2,set,sizeof set));
    for (size_t n=6;n<sizeof set;n++) CHECK(!sh_script_net_receive_raw(2,set,n));
    set[5]=4;
    CHECK(!sh_script_net_receive_raw(2,set,sizeof set));
    set[5]=3; set[9]=1;
    CHECK(!sh_script_net_receive_raw(2,set,sizeof set));
    set[9]=0; set[12]=0;
    CHECK(!sh_script_net_receive_raw(2,set,sizeof set));
    CHECK(hud_requests==1 && hud_changes==1);
    sh_script_net_set_hud_receiver(NULL);
    sh_script_net_reset();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static void test_skin_frames(void)
{
    uint8_t request[] = { 'S', 'H', SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_SKIN, 0, 255 };
    uint8_t set[] = { 'S', 'H', SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_SKIN, 0, 3, 37, 0, 0, 0,
                      'p', 'r', 'a', 'e', 't', 'o', 'r', 0 };
    setup_fake_env();
    sh_script_net_set_skin_receiver(receive_skin);
    g_fake_is_mp = g_fake_is_host = 1;
    g_fake_peer_count = 3;
    sh_script_set_realm(SH_API_REALM_SERVER);
    CHECK(!sh_script_net_receive_raw(1, set, sizeof set));
    CHECK(sh_script_net_receive_raw(1, request, sizeof request));
    CHECK(!sh_script_net_receive_raw(-1, request, sizeof request));
    g_fake_is_host = 0;
    g_fake_host_peer = 2;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(!sh_script_net_receive_raw(2, request, sizeof request));
    CHECK(!sh_script_net_receive_raw(1, set, sizeof set));
    CHECK(!sh_script_net_receive_raw(2, set, sizeof set - 1));
    CHECK(sh_script_net_receive_raw(2, set, sizeof set));
    set[5] = 4;
    CHECK(!sh_script_net_receive_raw(2, set, sizeof set));
    set[5] = 3;
    set[12] = 0;
    CHECK(!sh_script_net_receive_raw(2, set, sizeof set));
    CHECK(skin_requests == 1 && skin_changes == 1);
    sh_script_net_set_skin_receiver(NULL);
    sh_script_net_reset();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static void test_magazine_frames(void)
{
    sh_mag_message m = { SH_MAG_RELOAD, { 0x01000001u, 2, 3, 0, 4, 5 }, 0, 0 };
    uint8_t frame[5 + sizeof m] = {
        SH_NET_CUSTOM_MAGIC_0, SH_NET_CUSTOM_MAGIC_1, SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_MAGAZINE, 0
    };
    setup_fake_env();
    g_fake_is_mp = 1;
    g_fake_is_host = 1;
    g_fake_peer_count = 3;
    sh_script_set_realm(SH_API_REALM_SERVER);
    memcpy(frame + 5, &m, sizeof m);
    CHECK(!sh_script_net_receive_raw(-1, frame, sizeof frame));
    CHECK(!sh_script_net_receive_raw(1, frame, sizeof frame - 1));
    frame[12] = 0; /* A local entity number cannot identify a player. */
    CHECK(!sh_script_net_receive_raw(1, frame, sizeof frame));
    frame[12] = 1;
    frame[sizeof frame - 1] = 1; /* No proposed reserve or clip counts. */
    CHECK(!sh_script_net_receive_raw(1, frame, sizeof frame));
    frame[sizeof frame - 1] = 0;
    CHECK(sh_script_net_receive_raw(1, frame, sizeof frame));
    m.kind = SH_MAG_RESULT;
    memcpy(frame + 5, &m, sizeof m);
    CHECK(!sh_script_net_receive_raw(1, frame, sizeof frame));
    g_fake_is_host = 0;
    g_fake_host_peer = 2;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(!sh_script_net_receive_raw(0, frame, sizeof frame));
    CHECK(sh_script_net_receive_raw(2, frame, sizeof frame));
    frame[4] = 1;
    CHECK(!sh_script_net_receive_raw(2, frame, sizeof frame));
    sh_script_net_reset();
    sh_script_set_realm(SH_API_REALM_SERVER);
}

static void test_join_all_mods(void)
{
    sh_script_mod_desc mods[] = { { "moda1111", "Mod A" }, { "modb2222", "Mod B" } };
    setup_fake_env();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_local_peer = -1; g_fake_peer_count = 3;
    g_fake_connected = 7;
    g_fake_track = 0;
    memset(g_fake_unacked, 0, sizeof g_fake_unacked);
    sh_script_net_reset();
    g_src_mod_a = "api=1\nassert(net.set_var('score',12))\n";
    g_src_mod_b = "api=1\nassert(test_ent(2):set_net_var('hp',99))\n";
    CHECK(sh_script_map_start(mods, 2, &g_src, 1, 0.0) == 2);
    clear_sends();
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_JOIN));
    sh_script_net_player_join(&g_ents[1]);
    CHECK(g_ncustoms == 2);
    CHECK(g_customs[0].pkt[3] == SH_NET_SUBOP_VAR_SYNC && !memcmp(g_customs[0].pkt + 5, "moda1111", 8));
    CHECK(g_customs[1].pkt[3] == SH_NET_SUBOP_ENT_SYNC && !memcmp(g_customs[1].pkt + 5, "modb2222", 8));
    CHECK(g_customs[0].peer_mask == 2 && g_customs[1].peer_mask == 2);
    /* A new connection reusing the peer index must get its own snapshot
     * even inside the previous connection's request cooldown. */
    sh_script_net_left(2);
    sh_script_net_player_join(&g_ents[1]);
    CHECK(g_ncustoms == 4);
    sh_script_map_end();
    g_src_mod_a = "api=1\nassert(net.set_var('score',12))\n"
                  "on.player_join('ready',function(p) assert(net.send(1,'start',1)) end)\n";
    CHECK(sh_script_map_start(mods, 2, &g_src, 1, 0.0) == 2);
    clear_sends();
    sh_script_net_player_join(&g_ents[1]);
    CHECK(g_ncustoms == 3 && g_customs[0].pkt[3] == SH_NET_SUBOP_VAR_SYNC &&
          g_customs[1].pkt[3] == SH_NET_SUBOP_ENT_SYNC && g_customs[2].pkt[3] == SH_NET_SUBOP_MSG);
    sh_script_map_end();
    g_src_mod_a = g_src_mod_b = NULL;
    g_fake_connected = 0xFFFFu;
}

static unsigned g_says, g_prints, g_groups;
static char g_chat_text[SH_NET_CHAT_MAX + 1], g_chat_name[SH_NET_CHAT_MAX + 1];

static int chat_users(sh_net_user *out, int cap)
{
    if (cap < 2) return 0;
    memset(out, 0, 2 * sizeof *out);
    out[0].key = 0x100000001ull; out[0].peer = -1;
    out[1].key = 0x100000002ull; out[1].peer = 1;
    return 2;
}

static int chat_slot(int slot, uint64_t *key)
{
    if (slot < 0 || slot > 1) return 0;
    *key = slot == 0 ? 0x100000001ull : 0x100000002ull;
    return 1;
}

static int chat_admin(void) { return !g_fake_is_host; } /* admin and host can differ */
static unsigned chat_groups(int team) { return team ? 0x11u : 0xFFu; }
static int say_line(const char *text, unsigned groups)
{
    strcpy_s(g_chat_text, sizeof g_chat_text, text);
    g_says++;
    g_groups = groups;
    sh_script_net_chat(g_fake_is_host ? 0x100000001ull : 0x100000002ull, text, groups);
    return 1;
}

static int print_line(const char *text, const char *speaker)
{
    g_prints++;
    strcpy_s(g_chat_name, sizeof g_chat_name, speaker);
    strcpy_s(g_chat_text, sizeof g_chat_text, text);
    return 1;
}

static void test_chat(void)
{
    uint8_t data[] = { 0x44, 2, 0, 0, 0, 1, 0x11, 'h', 'i', 0 };
    uint8_t edited[SH_NET_CHAT_MAX + 7];
    sh_net_bitmsg bits = {0};
    sh_script_net_engine engine = g_fake_net_eng;
    engine.users = chat_users;
    engine.slot_user = chat_slot;
    engine.is_admin = chat_admin;
    engine.say = say_line;
    engine.print_chat = print_line;
    engine.chat_groups = chat_groups;
    bits.read_data = data;
    bits.cur_size = sizeof data;
    bits.read_count = 1;
    setup_fake_env();
    sh_script_net_set_engine(&engine);
    g_fake_is_host = 1;
    g_fake_local_peer = -1;
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_trace_buf[0] = 0;
    CHECK(run_lua(
        "api = 1\n"
        "assert(not net.is_admin() and net.is_host())\n"
        "assert(not pcall(net.say,'') and not pcall(net.say,string.rep('x',257)))\n"
        "assert(not pcall(net.say,'x',1) and not pcall(net.say,'a\\0b'))\n"
        "assert(not pcall(net.print_chat,'x','bad') and not pcall(net.print_chat,'x',{speaker=99}))\n"
        "on.before_chat('edit',function(p,t,team) assert(not net.say('recursive')); if t=='no' then return false end;"
        " assert(p and team); return p:index()..t end,{priority=8})\n"
        "on.before_chat('suffix',function(p,t) return t..'!' end)\n"
        "on.chat('observe',function(p,t,team) test_trace((p and p:index() or 'gone')..':'..t..':'..tostring(team)) end)\n"
    ));
    CHECK(sh_script_net_filter_chat(0x10, 1, &bits, edited) == 0);
    CHECK(sh_script_net_filter_chat(0x11, 1, NULL, edited) == 0);
    CHECK(sh_script_net_filter_chat(0x11, 1, &bits, edited) == 11);
    CHECK(!memcmp(edited, data + 1, 6) && !strcmp((char *)edited + 6, "1hi!"));
    CHECK(bits.read_count == 1 && bits.read_bit == 0 && data[7] == 'h');
    CHECK(sh_script_net_filter_chat(0x11, 0, &bits, edited) == -1);
    data[7] = 'n'; data[8] = 'o';
    CHECK(sh_script_net_filter_chat(0x11, 1, &bits, edited) == -1);
    bits.cur_size--;
    CHECK(sh_script_net_filter_chat(0x11, 1, &bits, edited) == 0);
    bits.cur_size++;
    sh_script_net_chat(0x100000002ull, "1hi!", 0x11);
    sh_script_net_chat(0x100000003ull, "after", 0xff);
    CHECK(!strcmp(g_trace_buf, "1:1hi!:true|gone:after:false|"));
    CHECK(mod_running());
    CHECK(run_lua(
        "api = 1\n" STEP_LUA
        "on.before_chat('filter',function(p,t) if t=='no' then return false end; return p:index()..t end)\n"
        "on.chat('loop',function(p,t) test_trace(t) end)\n"
        "STEPS={function() assert(not net.say('no')); assert(net.say('yes',true)) end}\n"
    ));
    g_trace_buf[0] = 0;
    step(1);
    CHECK(mod_running() && g_says == 1 && g_groups == 0x11 && !strcmp(g_trace_buf, "-1yes|"));
    sh_script_map_end();
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_CHAT) && !sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_CHAT));
    g_fake_is_host = 0;
    g_fake_local_peer = 1;
    g_fake_local_player_ent = &g_ents[1];
    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(run_lua(
        "api = 1\n"
        "assert(net.is_admin() and net.is_client())\n"
        "assert(net.say('client') and net.print_chat('local',{speaker='Test'}))\n"
    ));
    CHECK(g_says == 2 && g_groups == 0xFF && g_prints == 1);
    CHECK(!strcmp(g_chat_text, "local") && !strcmp(g_chat_name, "Test"));
    CHECK(sh_script_net_filter_chat(0x11, 1, &bits, edited) == 0);
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1;
    g_fake_is_mp = 0;
    g_fake_peer_count = 1;
    g_fake_local_peer = -1;
    g_fake_local_player_ent = &g_ents[0];
    engine.users = NULL;
    engine.slot_user = NULL;
    g_trace_buf[0] = 0;
    CHECK(run_lua(
        "api = 1\n" STEP_LUA
        "on.before_chat('edit',function(p,t) assert(p==net.peer(-1)); return t..'!' end)\n"
        "on.chat('solo',function(p,t,team) assert(p==net.peer(-1) and not team); test_trace(t) end)\n"
        "STEPS={function() assert(net.say('solo') and not net.say('solo',true)) end}\n"
    ));
    step(1);
    CHECK(mod_running() && g_says == 2 && g_prints == 2 && !strcmp(g_trace_buf, "solo!|"));
    sh_script_map_end();
    sh_script_net_set_engine(&g_fake_net_eng);
}

static void test_frame_batch(void)
{
    sh_script_net_engine eng = g_fake_net_eng;
    eng.batch_custom = 1;
    setup_fake_env();
    sh_script_net_reset();
    sh_script_net_set_engine(&eng);
    g_fake_is_host = 0;
    g_fake_is_mp = 1;
    g_fake_host_peer = 0;
    g_fake_connected = 1;
    g_fake_unacked[0] = 0;
    sh_script_set_realm(SH_API_REALM_CLIENT);
    clear_sends();
    CHECK(sh_script_net_send_input_mods(1));
    CHECK(sh_script_net_send_input_mods(2));
    CHECK(!g_ncustoms);
    sh_script_net_drain();
    CHECK(g_ncustoms == 1 && g_customs[0].len == 21);
    sh_script_set_realm(SH_API_REALM_SERVER);
    g_fake_is_host = 1;
    uint8_t *pkt = g_customs[0].pkt;
    CHECK(pkt[3] == SH_NET_SUBOP_BATCH);
    CHECK(!sh_script_net_receive_raw(0, pkt, 13));
    CHECK(!sh_script_net_receive_raw(0, pkt, 20));
    CHECK(!sh_script_net_peer_input_mods(0));
    CHECK(sh_script_net_receive_raw(0, pkt, 21));
    CHECK(sh_script_net_peer_input_mods(0) == 2);
    pkt[10] = SH_NET_SUBOP_BATCH;
    CHECK(!sh_script_net_receive_raw(0, pkt, 21));
    sh_script_net_set_engine(&g_fake_net_eng);
    sh_script_net_reset();
}

int main(void)
{
    test_frame_batch();
    test_bitmsg_layout();
    test_wire_encoders();
    test_bounds_and_truncation();
    test_solo_and_coop_routing();
    test_backpressure_and_reset();
    test_custom_packet_codec();
    test_custom_send_on_and_isolation();
    test_replicated_vars_and_sync();
    test_m2_client_realm_enforcement();
    test_per_peer_backpressure_and_teardown();
    test_receive_cap();
    test_product_frames();
    test_coop_local_player_and_input_mods();
    test_typed_channels();
    test_var_and_limits();
    test_entity_net_vars();
    test_entity_net_var_cap();
    test_late_join();
    test_join_all_mods();
    test_skin_frames();
    test_hud_frames();
    test_magazine_frames();
    test_chat();
    if (g_fail) return 1;
    printf("script_api_net_test: ok\n");
    return 0;
}
