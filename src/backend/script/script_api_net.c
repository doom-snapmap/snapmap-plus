/* script_api_net.c -- Host-driven stock SnapMap co-op presentation messages
 * (opcodes 0x18 and 0x7D-0x85) and session/peer inspection (Phase 2 Lane M1).
 *
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_net.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../engine_globals.h"
#endif

/* Verify exact 48-byte DOOM 2016 idBitMsg binary layout at compile time. */
typedef char sh_net_check_bitmsg_size[sizeof(sh_net_bitmsg) == 48 ? 1 : -1];

static const sh_script_net_engine *g_ne;
static int      g_net_registered;
static uint64_t g_rate_window_start_ms;
static uint32_t g_rate_window_bytes;

void sh_script_net_set_engine(const sh_script_net_engine *engine) { g_ne = engine; }

void sh_script_net_reset(void)
{
    g_rate_window_start_ms = 0;
    g_rate_window_bytes = 0;
}

/* ============================================================ pure idBitMsg codec */

void sh_net_bw_init(sh_net_bitwriter *bw, uint8_t *buf, size_t cap)
{
    if (!bw) return;
    bw->buf = buf;
    bw->cap = buf ? cap : 0;
    bw->byte_pos = 0;
    bw->bit_pos = 0;
    bw->temp = 0;
    bw->overflow = 0;
    if (buf && cap > 0) memset(buf, 0, cap);
}

int sh_net_bw_write_bits(sh_net_bitwriter *bw, uint32_t value, int num_bits)
{
    uint64_t mask;
    size_t need_bytes;
    if (!bw || !bw->buf || bw->overflow || num_bits <= 0 || num_bits > 32) {
        if (bw) bw->overflow = 1;
        return 0;
    }
    need_bytes = (bw->byte_pos * 8u + (size_t)bw->bit_pos + (size_t)num_bits + 7u) / 8u;
    if (need_bytes > bw->cap) {
        bw->overflow = 1;
        return 0;
    }
    mask = (num_bits == 32) ? 0xFFFFFFFFULL : ((1ULL << (unsigned)num_bits) - 1ULL);
    bw->temp |= ((uint64_t)value & mask) << (unsigned)bw->bit_pos;
    bw->bit_pos += num_bits;
    while (bw->bit_pos >= 8) {
        bw->buf[bw->byte_pos++] = (uint8_t)(bw->temp & 0xFFu);
        bw->temp >>= 8;
        bw->bit_pos -= 8;
    }
    if (bw->bit_pos > 0) {
        bw->buf[bw->byte_pos] = (uint8_t)(bw->temp & 0xFFu);
    }
    return 1;
}

int sh_net_bw_write_string(sh_net_bitwriter *bw, const char *str, size_t max_chars)
{
    size_t len;
    if (!bw || !bw->buf || bw->overflow) {
        if (bw) bw->overflow = 1;
        return 0;
    }
    /* idBitMsg::WriteString byte-aligns before writing bytes + NUL (VK 0x1402EF740). */
    if (bw->bit_pos > 0) {
        if (bw->byte_pos + 1u > bw->cap) { bw->overflow = 1; return 0; }
        bw->byte_pos++;
        bw->bit_pos = 0;
        bw->temp = 0;
    }
    len = str ? strlen(str) : 0u;
    if (max_chars > 0 && len > max_chars) len = max_chars;
    if (bw->byte_pos + len + 1u > bw->cap) {
        bw->overflow = 1;
        return 0;
    }
    if (len > 0) memcpy(bw->buf + bw->byte_pos, str, len);
    bw->buf[bw->byte_pos + len] = '\0';
    bw->byte_pos += len + 1u;
    return 1;
}

size_t sh_net_bw_size(const sh_net_bitwriter *bw)
{
    if (!bw || bw->overflow) return 0;
    return bw->byte_pos + (bw->bit_pos > 0 ? 1u : 0u);
}

void sh_net_br_init(sh_net_bitreader *br, const uint8_t *buf, size_t size)
{
    if (!br) return;
    br->buf = buf;
    br->size = buf ? size : 0;
    br->byte_pos = 0;
    br->bit_pos = 0;
    br->overflow = 0;
}

int sh_net_br_read_bits(sh_net_bitreader *br, int num_bits, uint32_t *out_value)
{
    uint32_t acc = 0;
    int got = 0;
    if (!br || !br->buf || br->overflow || num_bits <= 0 || num_bits > 32) {
        if (br) br->overflow = 1;
        return 0;
    }
    if (br->byte_pos * 8u + (size_t)br->bit_pos + (size_t)num_bits > br->size * 8u) {
        br->overflow = 1;
        return 0;
    }
    while (got < num_bits) {
        int avail = 8 - br->bit_pos;
        int take = num_bits - got;
        uint32_t chunk;
        if (take > avail) take = avail;
        chunk = ((uint32_t)(br->buf[br->byte_pos] >> br->bit_pos)) & ((1u << (unsigned)take) - 1u);
        acc |= chunk << (unsigned)got;
        br->bit_pos = (br->bit_pos + take) & 7;
        if (br->bit_pos == 0) br->byte_pos++;
        got += take;
    }
    if (out_value) *out_value = acc;
    return 1;
}

int sh_net_br_read_string(sh_net_bitreader *br, char *out, size_t out_cap)
{
    size_t n = 0;
    if (!br || !br->buf || br->overflow || !out || out_cap == 0) {
        if (br) br->overflow = 1;
        return 0;
    }
    /* idBitMsg::ReadString byte-aligns if (readBit & 7) != 0 (VK 0x1402EF3F0). */
    if ((br->bit_pos & 7) != 0) {
        br->byte_pos++;
        br->bit_pos = 0;
    }
    if (br->byte_pos >= br->size) {
        out[0] = '\0';
        br->overflow = 1;
        return 0;
    }
    while (br->byte_pos < br->size && br->buf[br->byte_pos] != '\0') {
        if (n + 1u < out_cap) out[n++] = (char)br->buf[br->byte_pos];
        br->byte_pos++;
    }
    out[n] = '\0';
    if (br->byte_pos < br->size && br->buf[br->byte_pos] == '\0') {
        br->byte_pos++;
        return 1;
    }
    br->overflow = 1;
    return 0;
}

/* ============================================================ stock message encoders */

int sh_net_encode_snap_message(uint8_t *buf, size_t cap, const char *text, int32_t style, size_t *out_len)
{
    sh_net_bitwriter bw;
    size_t max_chars;
    if (out_len) *out_len = 0;
    if (!buf || !text || !text[0] || cap < 6u) return 0;
    if (cap > SH_NET_MAX_PAYLOAD) cap = SH_NET_MAX_PAYLOAD;
    /* Reserve 1 byte for NUL + 4 bytes for 32-bit style; truncate long text safely. */
    max_chars = cap - 5u;
    if (max_chars > SH_NET_MAX_TEXT_LEN) max_chars = SH_NET_MAX_TEXT_LEN;
    sh_net_bw_init(&bw, buf, cap);
    if (!sh_net_bw_write_string(&bw, text, max_chars)) return 0;
    if (!sh_net_bw_write_bits(&bw, (uint32_t)style, 32)) return 0;
    if (out_len) *out_len = sh_net_bw_size(&bw);
    return 1;
}

int sh_net_encode_spawn_id24(uint8_t *buf, size_t cap, uint32_t spawn_id, size_t *out_len)
{
    sh_net_bitwriter bw;
    uint32_t low24 = spawn_id & 0xFFFFFFu;
    if (out_len) *out_len = 0;
    /* Reject invalid/sentinel spawn IDs (0x1FFFFFE is engine INVALID_SPAWN_ID). */
    if (!buf || cap < 3u || spawn_id == 0 || spawn_id == SH_SCRIPT_SPAWN_ID_NONE || low24 == 0x1FFFFEu)
        return 0;
    sh_net_bw_init(&bw, buf, cap);
    if (!sh_net_bw_write_bits(&bw, low24, 24)) return 0;
    if (out_len) *out_len = sh_net_bw_size(&bw);
    return 1;
}

int sh_net_encode_play_sound(uint8_t *buf, size_t cap, int32_t speaker_id, int32_t sound_id, int32_t flags, size_t *out_len)
{
    sh_net_bitwriter bw;
    if (out_len) *out_len = 0;
    if (!buf || cap < 12u) return 0;
    /* Verified in idClientGameMsg_PlaySnapSound::Serialize (VK 0x140B424D0) & Process (VK 0x140B305B0):
     *   wire[0..3]  = +0x18 (2nd arg to notice_PlaySnapSpeaker = sound_id)
     *   wire[4..7]  = +0x1C (3rd arg to notice_PlaySnapSpeaker = flags)
     *   wire[8..11] = +0x20 (1st arg to notice_PlaySnapSpeaker = speaker_id) */
    sh_net_bw_init(&bw, buf, cap);
    if (!sh_net_bw_write_bits(&bw, (uint32_t)sound_id, 32)) return 0;
    if (!sh_net_bw_write_bits(&bw, (uint32_t)flags, 32)) return 0;
    if (!sh_net_bw_write_bits(&bw, (uint32_t)speaker_id, 32)) return 0;
    if (out_len) *out_len = sh_net_bw_size(&bw);
    return 1;
}

int sh_net_encode_stop_id(uint8_t *buf, size_t cap, int32_t id, size_t *out_len)
{
    sh_net_bitwriter bw;
    if (out_len) *out_len = 0;
    if (!buf || cap < 4u) return 0;
    sh_net_bw_init(&bw, buf, cap);
    if (!sh_net_bw_write_bits(&bw, (uint32_t)id, 32)) return 0;
    if (out_len) *out_len = sh_net_bw_size(&bw);
    return 1;
}

int sh_net_encode_play_music(uint8_t *buf, size_t cap, int32_t music_id, int32_t music_type, size_t *out_len)
{
    sh_net_bitwriter bw;
    if (out_len) *out_len = 0;
    /* Verified in idClientGameMsg_PlaySnapMusic::Serialize (VK 0x140B3F740):
     * 2 bits (music_type: 0..3) + 32 bits (music_id) = 34 bits = 5 bytes. */
    if (!buf || cap < 5u || music_type < 0 || music_type > 3) return 0;
    sh_net_bw_init(&bw, buf, cap);
    if (!sh_net_bw_write_bits(&bw, (uint32_t)music_type, 2)) return 0;
    if (!sh_net_bw_write_bits(&bw, (uint32_t)music_id, 32)) return 0;
    if (out_len) *out_len = sh_net_bw_size(&bw);
    return 1;
}

int sh_net_encode_hide_show(uint8_t *buf, size_t cap, const int32_t *hide_ids, int hide_count,
                            const int32_t *show_ids, int show_count, size_t *out_len)
{
    sh_net_bitwriter bw;
    int i;
    size_t need;
    if (out_len) *out_len = 0;
    if (!buf || hide_count < 0 || show_count < 0) return 0;
    if (hide_count == 0 && show_count == 0) return 0;
    if ((hide_count > 0 && !hide_ids) || (show_count > 0 && !show_ids)) return 0;
    if (hide_count + show_count > SH_NET_MAX_HIDE_SHOW_IDS) return 0;
    need = 8u + 4u * (size_t)(hide_count + show_count);
    if (need > cap || need > SH_NET_MAX_PAYLOAD) return 0;
    /* Verified in idClientGameMsg_UpdateSnapClientHideShow::Serialize (VK 0x140B42370). */
    sh_net_bw_init(&bw, buf, cap);
    if (!sh_net_bw_write_bits(&bw, (uint32_t)hide_count, 32)) return 0;
    for (i = 0; i < hide_count; i++) {
        if (!sh_net_bw_write_bits(&bw, (uint32_t)hide_ids[i], 32)) return 0;
    }
    if (!sh_net_bw_write_bits(&bw, (uint32_t)show_count, 32)) return 0;
    for (i = 0; i < show_count; i++) {
        if (!sh_net_bw_write_bits(&bw, (uint32_t)show_ids[i], 32)) return 0;
    }
    if (out_len) *out_len = sh_net_bw_size(&bw);
    return 1;
}

/* ============================================================ host dispatch & rate guard */

static int valid_stock_opcode(int msg_id)
{
    return msg_id == SH_NET_MSG_HIDE_SHOW ||
           (msg_id >= SH_NET_MSG_SNAP_MESSAGE && msg_id <= SH_NET_MSG_DEACTIVATE_CAMERA);
}

static uint64_t net_now_ms(void)
{
    if (g_ne && g_ne->now_ms) return g_ne->now_ms();
    return GetTickCount64();
}

static int net_send_verified(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
    int mp;
    if (!valid_stock_opcode(msg_id) || !payload || len == 0 || len > SH_NET_MAX_PAYLOAD) return 0;
    if (!g_ne || !g_ne->send_reliable) return 0;
    if (g_ne->is_host && !g_ne->is_host()) return 0;

    mp = (g_ne->is_multiplayer && g_ne->is_multiplayer()) ? 1 : 0;
    if (!mp) {
        /* Solo mode: never push bytes onto the wire; still honor local delivery. */
        peer_mask = 0;
        if (!also_local) return 1;
    }

    if (peer_mask != 0) {
        uint64_t now = net_now_ms();
        uint32_t wire_cost = (uint32_t)(len + 1u);
        if (g_rate_window_start_ms == 0 || now < g_rate_window_start_ms ||
            (now - g_rate_window_start_ms) >= (uint64_t)SH_NET_RATE_WINDOW_MS) {
            g_rate_window_start_ms = now;
            g_rate_window_bytes = 0;
        }
        if (g_rate_window_bytes + wire_cost > SH_NET_RATE_BUDGET_BYTES) return 0;
        g_rate_window_bytes += wire_cost;
    }

    if (!also_local && peer_mask == 0) return 1;
    return g_ne->send_reliable(msg_id, payload, len, also_local ? 1 : 0, peer_mask);
}

/* ============================================================ C broadcast helpers */

int sh_script_net_broadcast_message(uint16_t peer_mask, int also_local, const char *text, int32_t style)
{
    uint8_t buf[SH_NET_MAX_PAYLOAD];
    size_t len = 0;
    if (!sh_net_encode_snap_message(buf, sizeof buf, text, style, &len)) return 0;
    return net_send_verified(SH_NET_MSG_SNAP_MESSAGE, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_transmission(uint16_t peer_mask, int also_local, uint32_t spawn_id)
{
    uint8_t buf[8];
    size_t len = 0;
    if (!sh_net_encode_spawn_id24(buf, sizeof buf, spawn_id, &len)) return 0;
    return net_send_verified(SH_NET_MSG_TRANSMISSION, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_codex(uint16_t peer_mask, int also_local, uint32_t spawn_id)
{
    uint8_t buf[8];
    size_t len = 0;
    if (!sh_net_encode_spawn_id24(buf, sizeof buf, spawn_id, &len)) return 0;
    return net_send_verified(SH_NET_MSG_CODEX, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_play_sound(uint16_t peer_mask, int also_local, int32_t speaker_id,
                                       int32_t sound_id, int32_t flags)
{
    uint8_t buf[16];
    size_t len = 0;
    if (!sh_net_encode_play_sound(buf, sizeof buf, speaker_id, sound_id, flags, &len)) return 0;
    return net_send_verified(SH_NET_MSG_PLAY_SOUND, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_stop_sound(uint16_t peer_mask, int also_local, int32_t speaker_id)
{
    uint8_t buf[8];
    size_t len = 0;
    if (!sh_net_encode_stop_id(buf, sizeof buf, speaker_id, &len)) return 0;
    return net_send_verified(SH_NET_MSG_STOP_SOUND, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_play_music(uint16_t peer_mask, int also_local, int32_t music_id, int32_t music_type)
{
    uint8_t buf[8];
    size_t len = 0;
    if (!sh_net_encode_play_music(buf, sizeof buf, music_id, music_type, &len)) return 0;
    return net_send_verified(SH_NET_MSG_PLAY_MUSIC, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_stop_music(uint16_t peer_mask, int also_local, int32_t music_id)
{
    uint8_t buf[8];
    size_t len = 0;
    if (!sh_net_encode_stop_id(buf, sizeof buf, music_id, &len)) return 0;
    return net_send_verified(SH_NET_MSG_STOP_MUSIC, buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_camera(uint16_t peer_mask, int also_local, uint32_t spawn_id, int activate)
{
    uint8_t buf[8];
    size_t len = 0;
    if (!sh_net_encode_spawn_id24(buf, sizeof buf, spawn_id, &len)) return 0;
    return net_send_verified(activate ? SH_NET_MSG_ACTIVATE_CAMERA : SH_NET_MSG_DEACTIVATE_CAMERA,
                             buf, len, also_local, peer_mask);
}

int sh_script_net_broadcast_hide_show(uint16_t peer_mask, int also_local, const int32_t *hide_ids, int hide_count,
                                      const int32_t *show_ids, int show_count)
{
    uint8_t buf[SH_NET_MAX_PAYLOAD];
    size_t len = 0;
    if (!sh_net_encode_hide_show(buf, sizeof buf, hide_ids, hide_count, show_ids, show_count, &len)) return 0;
    return net_send_verified(SH_NET_MSG_HIDE_SHOW, buf, len, also_local, peer_mask);
}

/* ============================================================ Lua target & arg helpers */

static int parse_target(lua_State *L, int idx, const char *call, uint16_t *out_mask, int *out_local)
{
    int t = lua_type(L, idx);
    *out_mask = 0;
    *out_local = 0;
    if (t == LUA_TNONE || t == LUA_TNIL) {
        *out_mask = 0xFFFFu;
        *out_local = 1;
        return 1;
    }
    if (t == LUA_TSTRING) {
        const char *s = lua_tostring(L, idx);
        if (!strcmp(s, "all")) {
            *out_mask = 0xFFFFu;
            *out_local = 1;
            return 1;
        }
        if (!strcmp(s, "remote")) {
            *out_mask = 0xFFFFu;
            *out_local = 0;
            return 1;
        }
        if (!strcmp(s, "local")) {
            *out_mask = 0;
            *out_local = 1;
            return 1;
        }
        sh_script_refuse(L, "\"%s\" target string must be \"all\", \"remote\", or \"local\"", call);
    }
    if (t == LUA_TNUMBER) {
        int is_int = 0;
        lua_Integer peer = lua_tointegerx(L, idx, &is_int);
        if (!is_int) sh_script_refuse(L, "\"%s\" peer target must be an integer (-1 or 0..15)", call);
        if (peer == -1) {
            *out_mask = 0;
            *out_local = 1;
            return 1;
        }
        if (peer >= 0 && peer <= 15) {
            *out_mask = (uint16_t)(1u << (unsigned)peer);
            *out_local = 0;
            return 1;
        }
        sh_script_refuse(L, "\"%s\" peer index must be -1 or 0..15", call);
    }
    {
        void *ent = sh_script_api_entity(L, idx, call, NULL);
        uint16_t mask = 0;
        int is_local = 0;
        if (!ent) return 0;
        if (sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER)
            sh_script_refuse(L, "\"%s\" target must be a player, peer index, \"all\", \"remote\", \"local\", or nil", call);
        if (!g_ne || !g_ne->player_target || !g_ne->player_target(ent, &mask, &is_local, NULL))
            return 0;
        *out_mask = mask;
        *out_local = is_local ? 1 : 0;
        return 1;
    }
}

static uint32_t parse_spawn_id_arg(lua_State *L, int idx, const char *call)
{
    int t = lua_type(L, idx);
    if (t == LUA_TNUMBER) {
        int is_int = 0;
        lua_Integer v = lua_tointegerx(L, idx, &is_int);
        if (!is_int || v <= 0 || v > 0xFFFFFFFFLL)
            sh_script_refuse(L, "\"%s\" spawn id must be a positive 32-bit integer", call);
        return (uint32_t)v;
    }
    {
        const sh_script_engine *e = sh_script_api_engine();
        void *ent = sh_script_api_entity(L, idx, call, NULL);
        if (!ent || !e || !e->spawn_id) return 0;
        return e->spawn_id(ent);
    }
}

static int parse_int_list(lua_State *L, int idx, const char *call, const char *arg_name,
                          int32_t *out, int cap, int *out_count)
{
    lua_Integer n, i;
    int t = lua_type(L, idx);
    *out_count = 0;
    if (t == LUA_TNONE || t == LUA_TNIL) return 1;
    if (t != LUA_TTABLE)
        sh_script_refuse(L, "\"%s\" %s must be an array of integers or nil", call, arg_name);
    n = (lua_Integer)lua_rawlen(L, idx);
    if (n < 0 || n > (lua_Integer)cap)
        sh_script_refuse(L, "\"%s\" %s exceeds maximum %d entries", call, arg_name, cap);
    for (i = 1; i <= n; i++) {
        int is_int = 0;
        lua_Integer v;
        lua_rawgeti(L, idx, i);
        v = lua_tointegerx(L, -1, &is_int);
        lua_pop(L, 1);
        if (!is_int)
            sh_script_refuse(L, "\"%s\" %s[%d] must be an integer", call, arg_name, (int)i);
        out[i - 1] = (int32_t)v;
    }
    *out_count = (int)n;
    return 1;
}

/* ============================================================ Lua bindings */

static int l_net_is_host(lua_State *L)
{
    int host = (g_ne && g_ne->is_host) ? (g_ne->is_host() != 0) : 1;
    lua_pushboolean(L, host);
    return 1;
}

static int l_net_is_multiplayer(lua_State *L)
{
    int mp = (g_ne && g_ne->is_multiplayer) ? (g_ne->is_multiplayer() != 0) : 0;
    lua_pushboolean(L, mp);
    return 1;
}

static int l_net_peer_count(lua_State *L)
{
    int count = (g_ne && g_ne->peer_count) ? g_ne->peer_count() : 1;
    if (count < 1) count = 1;
    lua_pushinteger(L, (lua_Integer)count);
    return 1;
}

static int l_net_local_peer(lua_State *L)
{
    int peer = (g_ne && g_ne->local_peer) ? g_ne->local_peer() : -1;
    lua_pushinteger(L, (lua_Integer)peer);
    return 1;
}

static int l_net_player_peer(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "net.player_peer", NULL);
    int peer = -1;
    if (!ent) { lua_pushnil(L); return 1; }
    if (sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER)
        sh_script_refuse(L, "\"net.player_peer\" requires a player handle");
    if (!g_ne || !g_ne->player_target || !g_ne->player_target(ent, NULL, NULL, &peer)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, (lua_Integer)peer);
    return 1;
}

static int l_net_show_message(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    const char *text;
    int32_t style;
    int ok = 0;
    if (!parse_target(L, 1, "net.show_message", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    text = luaL_checkstring(L, 2);
    if (!text[0]) sh_script_refuse(L, "\"net.show_message\" text must not be empty");
    style = (int32_t)luaL_optinteger(L, 3, 0);
    ok = sh_script_net_broadcast_message(mask, also_local, text, style);
    lua_pushboolean(L, ok);
    return 1;
}

static int l_net_send_transmission(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    uint32_t sid;
    if (!parse_target(L, 1, "net.send_transmission", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    sid = parse_spawn_id_arg(L, 2, "net.send_transmission");
    lua_pushboolean(L, sh_script_net_broadcast_transmission(mask, also_local, sid));
    return 1;
}

static int l_net_send_codex(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    uint32_t sid;
    if (!parse_target(L, 1, "net.send_codex", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    sid = parse_spawn_id_arg(L, 2, "net.send_codex");
    lua_pushboolean(L, sh_script_net_broadcast_codex(mask, also_local, sid));
    return 1;
}

static int l_net_play_sound(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    int32_t speaker_id, sound_id, flags;
    if (!parse_target(L, 1, "net.play_sound", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    speaker_id = (int32_t)luaL_checkinteger(L, 2);
    sound_id = (int32_t)luaL_checkinteger(L, 3);
    flags = (int32_t)luaL_optinteger(L, 4, 0);
    lua_pushboolean(L, sh_script_net_broadcast_play_sound(mask, also_local, speaker_id, sound_id, flags));
    return 1;
}

static int l_net_stop_sound(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    int32_t speaker_id;
    if (!parse_target(L, 1, "net.stop_sound", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    speaker_id = (int32_t)luaL_checkinteger(L, 2);
    lua_pushboolean(L, sh_script_net_broadcast_stop_sound(mask, also_local, speaker_id));
    return 1;
}

static int l_net_play_music(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    int32_t music_id, music_type;
    if (!parse_target(L, 1, "net.play_music", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    music_id = (int32_t)luaL_checkinteger(L, 2);
    music_type = (int32_t)luaL_optinteger(L, 3, 0);
    if (music_type < 0 || music_type > 3)
        sh_script_refuse(L, "\"net.play_music\" music_type must be 0..3");
    lua_pushboolean(L, sh_script_net_broadcast_play_music(mask, also_local, music_id, music_type));
    return 1;
}

static int l_net_stop_music(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    int32_t music_id;
    if (!parse_target(L, 1, "net.stop_music", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    music_id = (int32_t)luaL_checkinteger(L, 2);
    lua_pushboolean(L, sh_script_net_broadcast_stop_music(mask, also_local, music_id));
    return 1;
}

static int l_net_activate_camera(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    uint32_t sid;
    if (!parse_target(L, 1, "net.activate_camera", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    sid = parse_spawn_id_arg(L, 2, "net.activate_camera");
    lua_pushboolean(L, sh_script_net_broadcast_camera(mask, also_local, sid, 1));
    return 1;
}

static int l_net_deactivate_camera(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    uint32_t sid;
    if (!parse_target(L, 1, "net.deactivate_camera", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    sid = parse_spawn_id_arg(L, 2, "net.deactivate_camera");
    lua_pushboolean(L, sh_script_net_broadcast_camera(mask, also_local, sid, 0));
    return 1;
}

static int l_net_client_hide_show(lua_State *L)
{
    uint16_t mask = 0;
    int also_local = 0;
    int32_t hide_ids[SH_NET_MAX_HIDE_SHOW_IDS];
    int32_t show_ids[SH_NET_MAX_HIDE_SHOW_IDS];
    int hide_count = 0, show_count = 0;
    if (!parse_target(L, 1, "net.client_hide_show", &mask, &also_local)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    parse_int_list(L, 2, "net.client_hide_show", "hide_ids", hide_ids, SH_NET_MAX_HIDE_SHOW_IDS, &hide_count);
    parse_int_list(L, 3, "net.client_hide_show", "show_ids", show_ids, SH_NET_MAX_HIDE_SHOW_IDS, &show_count);
    if (hide_count + show_count > SH_NET_MAX_HIDE_SHOW_IDS)
        sh_script_refuse(L, "\"net.client_hide_show\" total ids exceed maximum %d", SH_NET_MAX_HIDE_SHOW_IDS);
    if (hide_count == 0 && show_count == 0) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, sh_script_net_broadcast_hide_show(mask, also_local, hide_ids, hide_count, show_ids, show_count));
    return 1;
}

#include "script_api_net.gen.h"

void sh_script_net_register(void)
{
    if (g_net_registered) return;
    g_net_registered = 1;
    sh_script_api_add_rows(k_api_net, K_API_NET_COUNT);
    sh_script_api_add_closer(sh_script_net_reset);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

/* Verified build 13954591 engine offsets (VK & GL identical). */
#define NET_SESSION_ACTING_LOBBY_VOFF 0x340u  /* idSession::GetActingGameStateLobby */
#define NET_LOBBY_HAS_ACTIVE_VOFF     0x028u  /* idLobby::HasActivePeers */
#define NET_LOBBY_NUM_USERS_VOFF      0x030u  /* idLobby::GetNumLobbyUsers */
#define NET_LOBBY_PEERS_OFF           0xB728u /* peer_t* array */
#define NET_LOBBY_PEER_COUNT_OFF      0xB730u /* int peer count */
#define NET_LOBBY_PEER_STRIDE         0x4B8u  /* sizeof(peer_t); state==2 is connected */
#define NET_COMMON_RELIABLE_VOFF      0x3D8u  /* idCommonLocal::ProcessGameReliableMessage */
#define NET_PLAYER_IS_LOCAL_VOFF      0x7E8u  /* idPlayer::IsLocallyControlled */

typedef void     (*net_send_to_peers_fn)(void *lobby, int game_msg_id, const sh_net_bitmsg *msg,
                                         uint8_t also_local, uint16_t peer_mask);
typedef uint16_t (*net_player_peer_mask_fn)(void *player);
typedef uint8_t  (*net_game_is_server_fn)(void *game);
typedef void    *(*net_acting_lobby_fn)(void *session);
typedef uint8_t  (*net_lobby_bool_fn)(void *lobby);
typedef int      (*net_lobby_int_fn)(void *lobby);
typedef void     (*net_common_reliable_fn)(void *common, int game_msg_id, const sh_net_bitmsg *msg, int peer);
typedef uint8_t  (*net_player_local_fn)(void *player);

static net_send_to_peers_fn    g_fn_send_to_peers;
static net_player_peer_mask_fn g_fn_player_peer_mask;
static net_game_is_server_fn   g_fn_game_is_server;
static void                  **g_session_slot;
static void                  **g_game_slot;
static void                  **g_common_slot;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static void *eng_acting_lobby(void)
{
    void *lobby = NULL;
    if (!g_session_slot) return NULL;
    __try {
        void *session = *g_session_slot;
        if (session) {
            void **vt = *(void ***)session;
            if (vt) lobby = ((net_acting_lobby_fn)vt[NET_SESSION_ACTING_LOBBY_VOFF / sizeof(void *)])(session);
        }
    } __except (av_only(GetExceptionCode())) {
        lobby = NULL;
    }
    return lobby;
}

static int eng_connected_remote_peers(void *lobby)
{
    int connected = 0;
    if (!lobby) return 0;
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *peers = *(const uint8_t *const *)(lb + NET_LOBBY_PEERS_OFF);
        int count = *(const int *)(lb + NET_LOBBY_PEER_COUNT_OFF);
        int i;
        if (peers && count > 0 && count <= 64) {
            for (i = 0; i < count; i++) {
                const int *state = (const int *)(peers + (size_t)i * NET_LOBBY_PEER_STRIDE);
                if (*state == 2) connected++;
            }
        }
    } __except (av_only(GetExceptionCode())) {
        connected = 0;
    }
    return connected;
}

static int eng_is_host(void)
{
    int host = 1;
    if (!g_game_slot || !g_fn_game_is_server) return 1;
    __try {
        void *game = *g_game_slot;
        if (game) host = g_fn_game_is_server(game) != 0 ? 1 : 0;
    } __except (av_only(GetExceptionCode())) {
        host = 1;
    }
    return host;
}

static int eng_is_multiplayer(void)
{
    void *lobby = eng_acting_lobby();
    int mp = 0;
    if (!lobby) return 0;
    if (eng_connected_remote_peers(lobby) > 0) return 1;
    __try {
        void **vt = *(void ***)lobby;
        if (vt) {
            uint8_t active = ((net_lobby_bool_fn)vt[NET_LOBBY_HAS_ACTIVE_VOFF / sizeof(void *)])(lobby);
            int users = ((net_lobby_int_fn)vt[NET_LOBBY_NUM_USERS_VOFF / sizeof(void *)])(lobby);
            mp = (active != 0 || users > 1) ? 1 : 0;
        }
    } __except (av_only(GetExceptionCode())) {
        mp = 0;
    }
    return mp;
}

static int eng_peer_count(void)
{
    void *lobby = eng_acting_lobby();
    int remote = eng_connected_remote_peers(lobby);
    return 1 + remote;
}

static int eng_local_peer(void)
{
    /* On the host, idLobby represents the local host peer as -1 (SendToUser / SendToPeers). */
    return -1;
}

static int eng_player_target(void *player, uint16_t *out_mask, int *out_is_local, int *out_peer_index)
{
    uint16_t mask = 0;
    int is_local = 0;
    int peer = -1;
    if (!player) return 0;
    __try {
        void **vt = *(void ***)player;
        if (vt) is_local = ((net_player_local_fn)vt[NET_PLAYER_IS_LOCAL_VOFF / sizeof(void *)])(player) != 0 ? 1 : 0;
        if (g_fn_player_peer_mask) mask = g_fn_player_peer_mask(player);
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    if (mask != 0) {
        int b;
        for (b = 0; b < 16; b++) {
            if ((mask & (uint16_t)(1u << (unsigned)b)) != 0) { peer = b; break; }
        }
    } else if (is_local) {
        peer = -1;
    }
    if (out_mask) *out_mask = mask;
    if (out_is_local) *out_is_local = is_local;
    if (out_peer_index) *out_peer_index = peer;
    return 1;
}

static int eng_send_reliable(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
    sh_net_bitmsg bmsg;
    void *lobby;
    int ok = 0;
    if (!payload || len == 0 || len > SH_NET_MAX_PAYLOAD) return 0;

    memset(&bmsg, 0, sizeof bmsg);
    bmsg.write_data = NULL;
    bmsg.read_data = payload;
    bmsg.max_size = SH_NET_ENGINE_MAX_MSG;
    bmsg.cur_size = (int32_t)len;

    lobby = eng_acting_lobby();
    if (lobby && g_fn_send_to_peers) {
        __try {
            g_fn_send_to_peers(lobby, msg_id, &bmsg, (uint8_t)(also_local ? 1 : 0), peer_mask);
            ok = 1;
        } __except (av_only(GetExceptionCode())) {
            ok = 0;
        }
        return ok;
    }

    /* Solo fallback when no active lobby object is available: deliver directly to local common. */
    if (also_local && g_common_slot) {
        __try {
            void *common = *g_common_slot;
            if (common) {
                void **vt = *(void ***)common;
                if (vt) {
                    ((net_common_reliable_fn)vt[NET_COMMON_RELIABLE_VOFF / sizeof(void *)])(common, msg_id, &bmsg, -1);
                    ok = 1;
                }
            }
        } __except (av_only(GetExceptionCode())) {
            ok = 0;
        }
    }
    return ok;
}

static const sh_script_net_engine k_net_engine = {
    eng_is_host,
    eng_is_multiplayer,
    eng_peer_count,
    eng_local_peer,
    eng_player_target,
    eng_send_reliable,
    NULL
};

static void **decode_rip_slot(const uint8_t *site)
{
    int32_t disp = 0;
    if (!site || site[0] != 0x48 || site[1] != 0x8B || site[2] != 0x0D) return NULL;
    memcpy(&disp, site + 3, 4);
    return (void **)(site + 7 + (intptr_t)disp);
}

int sh_script_net_install(const uint8_t *module_base)
{
    sig_result r;
    int ok = 0;
    if (!module_base) return 0;

    if (sig_resolve_one(module_base, &SH_NET_SIGNATURES[SH_NET_SIG_LOBBY_SEND_TO_PEERS], &r) == SIG_OK) {
        g_fn_send_to_peers = (net_send_to_peers_fn)r.addr;
        g_common_slot = decode_rip_slot((const uint8_t *)r.addr + SH_NET_SENDPEERS_COMMON_OFF);
        ok++;
    }
    if (sig_resolve_one(module_base, &SH_NET_SIGNATURES[SH_NET_SIG_PLAYER_PEER_MASK], &r) == SIG_OK) {
        g_fn_player_peer_mask = (net_player_peer_mask_fn)r.addr;
        g_session_slot = decode_rip_slot((const uint8_t *)r.addr + SH_NET_PEERMASK_SESSION_OFF);
        g_game_slot = decode_rip_slot((const uint8_t *)r.addr + SH_NET_PEERMASK_GAME_OFF);
        ok++;
    }
    if (sig_resolve_one(module_base, &SH_NET_SIGNATURES[SH_NET_SIG_GAME_IS_SERVER], &r) == SIG_OK) {
        g_fn_game_is_server = (net_game_is_server_fn)r.addr;
        ok++;
    }
    if (!g_common_slot) {
        g_common_slot = (void **)glb_resolve(module_base, "validator_manager", NULL);
    }
    if (!g_game_slot) {
        g_game_slot = (void **)glb_resolve(module_base, "game_manager_slot", NULL);
    }

    sh_script_net_set_engine(&k_net_engine);
    sh_script_net_register();
    if (ok >= 3 && g_session_slot && g_game_slot && g_common_slot) {
        backend_log("SCRIPTS: host co-op reliable presentation transport (0x18, 0x7D-0x85) resolved");
        return 1;
    }
    backend_log("SCRIPTS: host co-op transport partially resolved; solo-only fallback active");
    return 0;
}

#endif /* SH_SCRIPT_PURE */
