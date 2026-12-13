/* script_net_test.c -- offline pure-C + Lua VM unit tests for:
 *   - Phase 2 Lane M1: Host-driven stock SnapMap presentation messages (0x18, 0x7D-0x85)
 *   - Phase 6 Lane M2: Client presentation realm enforcement (net.realm, net.is_client)
 *   - Phase 6 Lane M3: Rate-capped custom 0x32 messaging (net.send, net.on) and
 *     replicated variables (net.set_var, net.get_var, net.on_var) with mod-salt isolation. */
#include <windows.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/script_api_net.h"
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

static fake_ent g_ents[4];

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
    for (i = 0; i < 4; i++)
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
    if (idx >= 0 && idx < 4 && g_ents[idx].alive) return g_ents[idx].id;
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
    f_net_peer_unacked
};

/* Test-only Lua helper to push a fake entity handle by index. */
static int l_test_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= 4 || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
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
    { "test_ent",   l_test_ent,   SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, 1, SH_API_NO_UPVALUE, 1 },
    { "test_trace", l_test_trace, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, 1, SH_API_NO_UPVALUE, 1 }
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

static char g_log_buf[8192];
static void log_cb(void *ctx, const char *line)
{
    (void)ctx;
    if (strlen(g_log_buf) + strlen(line) + 2 < sizeof g_log_buf) {
        strcat_s(g_log_buf, sizeof g_log_buf, line);
        strcat_s(g_log_buf, sizeof g_log_buf, "\n");
    }
}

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
    CHECK(!sh_net_encode_spawn_id24(guarded, 8u, 0x011FFFFEu, &len));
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
    sh_script_api_register();
    sh_script_net_set_engine(&g_fake_net_eng);
    sh_script_net_register();
    sh_script_api_add_rows(k_test_rows, sizeof k_test_rows / sizeof k_test_rows[0]);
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
    CHECK(sh_script_net_effective_unacked(200, 30, 63) == 200);
    CHECK(sh_script_net_effective_unacked(200, 31, 63) == (int)SH_NET_UNACKED_LIMIT);
    CHECK(sh_script_net_effective_unacked(4500, 31, 63) == 4500);
    CHECK(sh_script_net_effective_unacked(-5, 0, 63) == 0);
    CHECK(sh_script_net_effective_unacked(500, 100, 0) == 500);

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
        "    if payload.once then h:remove() end\n"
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

/* ---- 8. M3: net.set_var -> VAR_SET -> client net.get_var + net.on_var + VAR_SYNC ---- */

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
        "assert(net.get_var('wave') == nil)\n"
        "assert(net.set_var('wave', { num = 3, boss = true }) == true)\n"
        "assert(net.get_var('wave').num == 3)\n"
        "assert(net.get_var('wave').boss == true)\n"
        "assert(net.set_var('score', 420) == true)\n"
        "assert(net.set_var('wave', nil) == true)\n"
        "assert(net.get_var('wave') == nil)\n"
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
        "    test_trace('C:' .. k .. '=' .. tostring(val and val.num or 'nil') .. ':' .. tostring(net.get_var('wave') and net.get_var('wave').boss or 'nil'))\n"
        "end)\n"
        "net.on_var('score', function(val, k)\n"
        "    test_trace('C:' .. k .. '=' .. tostring(val) .. ':' .. tostring(net.get_var('score')))\n"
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
    CHECK(run_lua("api = 1\nassert(net.get_var('score') == nil)\nassert(net.get_var('wave') == nil)\n"));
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
        "on.player_input('i', function() end)\n"
        "on.add('hud_paint', 'h2', function() end)\n"
        "on.unhook('hud_paint', 'h2')\n"
        "local h = net.on('hud_sync', function() end)\n"
        "h:remove()\n"
        "assert(net.send(nil, 'client_ready', { ok = true }) == true)\n"
        "assert(net.send('host', 'client_ping', 123) == true)\n"
        "assert(net.get_var('missing') == nil)\n"
        "local ps = players()\n"
        "assert(#ps == 2)\n"
        "local pos = ps[1]:position()\n"
        "assert(pos.x == 10 and pos.y == 20 and pos.z == 30)\n"
        "assert(difficulty() == 2)\n"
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
        "expect_host_only('spawn', function() spawn('ai/imp', {x=0,y=0,z=0}) end)\n"
        "expect_host_only('set_position', function() ps[1]:set_position({x=1,y=2,z=3}) end)\n"
        "expect_host_only('set_health', function() ps[1]:set_health(50) end)\n"
        "expect_host_only('time_scale', function() time_scale(0.5) end)\n"
        "-- Load-time declarative & server hook registrations MUST no-op harmlessly without killing the client VM\n"
        "on.spawn('ai/imp', function() error('server hook must never fire on client') end)\n"
        "on.think('ai/imp', function() error('server hook must never fire on client') end)\n"
        "on.before_damage('bd', function() error('server hook must never fire on client') end)\n"
        "on.player_move('pm', function() error('server hook must never fire on client') end)\n"
        "on.weapon_holster('wh', function() error('server hook must never fire on client') end)\n"
        "on.weapon_deploy('wd', function() error('server hook must never fire on client') end)\n"
        "on.weapon_fire('wf', function() error('server hook must never fire on client') end)\n"
        "on.add('before_damage', 'bd2', function() end)\n"
        "on.unhook('before_damage', 'bd2')\n"
        "local eb = on.enemy('ai/imp')\n"
        "assert(type(eb) == 'table')\n"
        "eb.spawn('ai/imp', function() end)\n"
        "local enemy_kit = require('enemy')\n"
        "enemy_kit.bind('ai/imp', {\n"
        "    bind = function(def) test_trace('EBIND:' .. tostring(def)) end,\n"
        "    spawn = function() end, think = function() end, damage = function() end,\n"
        "    death = function() end, remove = function() end, pain = function() end,\n"
        "    projectile = function() end, frame = function() end,\n"
        "})\n"
        "on.input('node', function() end)\n"
        "on.signal('ai_killed', function() end)\n"
        "fsm.condition('C', function() return true end)\n"
        "fsm.snippet('SN', function() end)\n"
        "fsm.transition('TR', function() return false end)\n"
        "fsm.state('ST', { enter = function() end, update = function() end, exit = function() end })\n"
    ));
    CHECK(sh_script_status("nettest") == SH_SCRIPT_RUNNING);
    CHECK(strstr(g_trace_buf, "EBIND:ai/imp|") != NULL);
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_DAMAGE));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_PLAYER_MOVE));
    CHECK(!sh_script_hook_active(SH_SCRIPT_HOOK_WEAPON_HOLSTER));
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

/* ---- 13. Co-op local_player() + net.player_peer client host-entity isolation + scope-0 modifier sync ---- */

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
        "local ps = players()\n"
        "assert(#ps == 2)\n"
        "assert(local_player() == ps[1])\n"
        "assert(local_player() ~= ps[2])\n"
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
        "on.weapon_holster('wh', function() return false end)\n"
        "on.enemy('ai/imp').think('ai/imp', function() end)\n"
        "fsm.state('S', { enter = function() end })\n"
        "local ps = players()\n"
        "assert(#ps == 2)\n"
        "assert(local_player() == ps[2])\n"
        "assert(local_player() ~= ps[1])\n"
        "assert(net.player_peer(ps[1]) == nil)\n"
        "assert(net.player_peer(ps[1]) ~= net.local_peer())\n"
        "assert(net.player_peer(ps[2]) == net.local_peer())\n"
        "net.on('hud_evt', function(peer, payload)\n"
        "    test_trace('CLI_RX:' .. tostring(local_player() == ps[2]) .. ':' .. tostring(payload))\n"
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

    /* When local_player has not spawned yet (NULL), local_player() returns nil cleanly. */
    g_fake_local_player_ent = NULL;
    CHECK(run_lua("api = 1\nassert(local_player() == nil)\n"));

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
        sh_mag_message m = { SH_MAG_RELOAD, { 1, 2, 3, 0, 0, 6 }, 0, 0 };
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
        sh_mag_message m = { SH_MAG_RESULT, { 1, 2, 3, 0, 0, 6 }, 6, 0 };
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

int main(void)
{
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
    if (g_fail) return 1;
    printf("script_net_test: ok\n");
    return 0;
}
