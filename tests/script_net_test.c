/* script_net_test.c -- offline pure-C + Lua VM unit tests for Phase 2 Lane M1:
 * Host-driven stock SnapMap co-op presentation messages (0x18, 0x7D-0x85) and
 * session/peer inspection. */
#include <windows.h>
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

static recorded_send g_sends[32];
static int           g_nsends = 0;
static int           g_fake_is_host = 1;
static int           g_fake_is_mp = 0;
static int           g_fake_peer_count = 1;
static int           g_fake_local_peer = -1;
static uint64_t      g_fake_now_ms = 1000;

static void clear_sends(void) { g_nsends = 0; memset(g_sends, 0, sizeof g_sends); }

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

static int f_net_send_reliable(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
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

static const sh_script_net_engine g_fake_net_eng = {
    f_net_is_host,
    f_net_is_mp,
    f_net_peer_count,
    f_net_local_peer,
    f_net_player_target,
    f_net_send_reliable,
    f_net_now_ms
};

/* Test-only Lua helper to push a fake entity handle by index. */
static int l_test_ent(lua_State *L)
{
    int idx = (int)luaL_checkinteger(L, 1);
    if (idx < 0 || idx >= 4 || !g_ents[idx].alive) { lua_pushnil(L); return 1; }
    sh_script_api_push_engine_entity(L, &g_ents[idx]);
    return 1;
}

static const sh_script_api_row k_test_rows[] = {
    { "test_ent", l_test_ent, SH_SCRIPT_API_GLOBAL, 0, SH_API_REALM_SHARED, SH_API_TEARDOWN_NONE, 1, SH_API_NO_UPVALUE }
};

/* Minimal in-memory script source */
static const char *g_src_text = NULL;
static int src_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (!strcmp(salt, "nettest") && g_src_text) { fn(fc, "main.lua"); return 1; }
    return 0;
}
static int src_read(void *c, const char *salt, const char *rel, char **out, size_t *len)
{
    (void)c;
    if (strcmp(salt, "nettest") || strcmp(rel, "main.lua") || !g_src_text) return 0;
    *len = strlen(g_src_text);
    *out = _strdup(g_src_text);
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
    g_fake_script_eng.kind = f_kind;
    g_fake_script_eng.class_name = f_class_name;
    g_fake_script_eng.is_class = f_is_class;

    sh_script_handles_set_resolver(f_resolve);
    sh_script_api_set_engine(&g_fake_script_eng);
    sh_script_net_set_engine(&g_fake_net_eng);
    sh_script_net_register();
    sh_script_api_add_rows(k_test_rows, 1);
}

static void test_solo_and_coop_routing(void)
{
    setup_fake_env();

    /* ---- Solo mode: host=1, mp=0, peers=1 ---- */
    g_fake_is_host = 1; g_fake_is_mp = 0; g_fake_peer_count = 1; g_fake_local_peer = -1;
    g_fake_now_ms = 1000;
    sh_script_net_reset();
    clear_sends();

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

/* ---- 5. Rate-limit protection & map_end teardown ---- */

static void test_rate_limit_and_reset(void)
{
    int i, sent = 0;
    char msg[200];
    memset(msg, 'X', sizeof msg - 1);
    msg[sizeof msg - 1] = '\0';

    g_fake_is_host = 1; g_fake_is_mp = 1; g_fake_peer_count = 2;
    g_fake_now_ms = 5000;
    sh_script_net_set_engine(&g_fake_net_eng);
    sh_script_net_reset();
    clear_sends();

    /* Each message is 199 + 1 + 4 = 204 bytes (+1 header = 205 wire cost).
     * Budget is 4096 bytes -> floor(4096 / 205) = 19 messages allowed; 20th refused. */
    for (i = 0; i < 25; i++) {
        if (sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0)) sent++;
    }
    CHECK(sent == 19);
    CHECK(g_nsends == 19);

    /* Advancing clock past SH_NET_RATE_WINDOW_MS reopens the budget cleanly. */
    g_fake_now_ms += SH_NET_RATE_WINDOW_MS;
    CHECK(sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0) == 1);

    /* Saturate again, then verify sh_script_map_end() (registered closer) clears budget. */
    while (sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0)) {}
    CHECK(sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0) == 0);
    sh_script_map_end();
    CHECK(sh_script_net_broadcast_message(0xFFFFu, 0, msg, 0) == 1);
}

int main(void)
{
    test_bitmsg_layout();
    test_wire_encoders();
    test_bounds_and_truncation();
    test_solo_and_coop_routing();
    test_rate_limit_and_reset();
    if (g_fail) return 1;
    printf("script_net_test: ok\n");
    return 0;
}
