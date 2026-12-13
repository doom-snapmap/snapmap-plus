/* script_api_net.c -- Co-op presentation messages (Phase 2 Lane M1), client
 * presentation realm inspection (Phase 6 Lane M2), and mod-scoped custom
 * messaging & replicated variables over vanilla-safe wire byte 0x32 (Phase 6
 * Lane M3), held back while a peer's reliable queue is full and capped on
 * receipt; scope 0 of 0x32 carries the product's own lobby control frames.
 *
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_net.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../engine_globals.h"
#include "../entity.h"
#include "../hook.h"
#endif

/* Verify exact 48-byte DOOM 2016 idBitMsg binary layout at compile time. */
typedef char sh_net_check_bitmsg_size[sizeof(sh_net_bitmsg) == 48 ? 1 : -1];

#define SHS_REG_NET_CBS  "snapmap-plus.net_cbs"
#define SHS_REG_NET_GC   "snapmap-plus.net_gc"
#define SHS_MT_NET_HOOK  "net_hook"
#define SHS_MT_NET_GC    "snapmap-plus.net_gc_mt"

#define NET_MAX_RX_QUEUE     256
#define NET_MAX_VARS         512
#define NET_MAX_SYNC_PAIRS   64
#define NET_MAX_DISPATCH_DEP 4

typedef struct net_rate_bucket {
    uint64_t start_ms;
    uint32_t bytes;
} net_rate_bucket;

/* One send held in a target's local queue until the peer's reliable queue has room. */
typedef struct net_tx_node {
    struct net_tx_node *next;
    int      stock;        /* 1: a stock game message (msg_id); 0: a custom 0x32 packet */
    int      msg_id;
    uint32_t len;
    uint8_t  data[1];
} net_tx_node;

typedef struct net_tx_queue {
    net_tx_node *head, *tail;
    uint32_t     bytes;
} net_tx_queue;

#define NET_TX_HOST     SH_NET_MAX_PEERS           /* the target a client's sends go to */
#define NET_TX_TARGETS  (SH_NET_MAX_PEERS + 1)

typedef struct net_listener {
    uint32_t   id;
    int        is_var;
    char       salt[SH_NET_MAX_SALT_LEN + 1];
    char       key[SH_NET_MAX_CHANNEL_LEN + 1];
    lua_State *L;
} net_listener;

typedef struct net_hook_ud {
    uint32_t id;
} net_hook_ud;

typedef struct net_var_entry {
    int     used;
    char    salt[SH_NET_MAX_SALT_LEN + 1];
    char    key[SH_NET_MAX_CHANNEL_LEN + 1];
    uint8_t val[SH_NET_CUSTOM_MAX_PACKET];
    size_t  val_len;
} net_var_entry;

typedef struct net_rx_pkt {
    int     sender_peer;
    size_t  len;
    uint8_t data[SH_NET_CUSTOM_MAX_PACKET];
} net_rx_pkt;

static const sh_script_net_engine *g_ne;
static int             g_net_registered;
static SRWLOCK         g_net_lock = SRWLOCK_INIT;

/* Sends held per target (the peers, then the host) while its reliable queue is full. */
static net_tx_queue    g_tx[NET_TX_TARGETS];
/* Received 0x32 bytes per sending peer in the current window. */
static net_rate_bucket g_rx_rate[SH_NET_MAX_PEERS];
static sh_net_product_fn g_product_fn;
/* Remote client physical modifier key bitmask (SH_NET_MOD_*) synced per peer for cmd:key_held on the host. */
static uint8_t         g_peer_input_mods[SH_NET_MAX_PEERS];

/* Mod-scoped net.on / net.on_var listeners. */
static net_listener   *g_listeners = NULL;
static int             g_nlisteners = 0;
static int             g_clisteners = 0;
static uint32_t        g_next_listener_id = 1;

/* Mod-scoped replicated variable cache (raw encoded typed values). */
static net_var_entry  *g_vars = NULL;
static int             g_nvars = 0;
static int             g_cvars = 0;

/* Bounded FIFO queue of incoming validated 0x32 packets. */
static net_rx_pkt     *g_rx_queue = NULL;
static int             g_rx_head = 0;
static int             g_rx_count = 0;

static __declspec(thread) int t_net_dispatch_depth = 0;

void sh_script_net_set_engine(const sh_script_net_engine *engine) { g_ne = engine; }

void sh_script_net_reset(void)
{
    AcquireSRWLockExclusive(&g_net_lock);
    for (int t = 0; t < NET_TX_TARGETS; t++) {
        net_tx_node *n = g_tx[t].head;
        while (n) { net_tx_node *next = n->next; free(n); n = next; }
    }
    memset(g_tx, 0, sizeof g_tx);
    memset(g_rx_rate, 0, sizeof g_rx_rate);
    memset(g_peer_input_mods, 0, sizeof g_peer_input_mods);

    free(g_listeners);
    g_listeners = NULL;
    g_nlisteners = 0;
    g_clisteners = 0;
    g_next_listener_id = 1;

    free(g_vars);
    g_vars = NULL;
    g_nvars = 0;
    g_cvars = 0;

    free(g_rx_queue);
    g_rx_queue = NULL;
    g_rx_head = 0;
    g_rx_count = 0;
    ReleaseSRWLockExclusive(&g_net_lock);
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

/* ---- send-side backpressure ---------------------------------------------------------------------------------
 * Every remote send goes out at once when its target's local queue is empty and the peer's reliable queue holds
 * no more than SH_NET_UNACKED_LIMIT bytes with it; otherwise it waits in that target's queue (in order) and leaves
 * as the peer acknowledges. A target whose queue would pass SH_NET_TX_QUEUE_BYTES refuses the send. Without the
 * engine's counter (peer_unacked NULL) sends go out as before. Callers hold g_net_lock. */

static int tx_peer_of(int target)
{
    if (target < NET_TX_HOST) return target;
    return (g_ne && g_ne->host_peer) ? g_ne->host_peer() : -1;
}

/* The target's unacknowledged bytes, or -1 when it is not connected. */
static int tx_unacked(int target)
{
    int peer = tx_peer_of(target);
    if (peer < 0 || peer >= SH_NET_MAX_PEERS || !g_ne || !g_ne->peer_unacked) return -1;
    return g_ne->peer_unacked(peer);
}

static int tx_fits(int target, uint32_t len)
{
    int unacked = tx_unacked(target);
    return unacked >= 0 && !g_tx[target].head && (uint32_t)unacked + len + 1u <= SH_NET_UNACKED_LIMIT;
}

static int tx_wire(int stock, int msg_id, const uint8_t *data, uint32_t len, int also_local, int to_host,
                   uint16_t mask)
{
    if (stock) return g_ne->send_reliable(msg_id, data, len, also_local, mask);
    return g_ne->send_custom(data, len, to_host, mask);
}

static int tx_hold(int target, int stock, int msg_id, const uint8_t *data, uint32_t len)
{
    net_tx_node *n;
    if (g_tx[target].bytes + len > SH_NET_TX_QUEUE_BYTES) return 0;
    n = (net_tx_node *)malloc(sizeof *n + len);
    if (!n) return 0;
    n->next = NULL;
    n->stock = stock;
    n->msg_id = msg_id;
    n->len = len;
    memcpy(n->data, data, len);
    if (g_tx[target].tail) g_tx[target].tail->next = n; else g_tx[target].head = n;
    g_tx[target].tail = n;
    g_tx[target].bytes += len;
    return 1;
}

static void tx_drain_locked(void)
{
    if (!g_ne || !g_ne->peer_unacked) return;
    for (int t = 0; t < NET_TX_TARGETS; t++) {
        while (g_tx[t].head) {
            net_tx_node *n = g_tx[t].head;
            int unacked = tx_unacked(t);
            if (unacked >= 0 && (uint32_t)unacked + n->len + 1u > SH_NET_UNACKED_LIMIT) break;
            /* Sent, or dropped with a peer that left (a refused send is not retried). */
            if (unacked >= 0)
                (void)tx_wire(n->stock, n->msg_id, n->data, n->len, 0, t == NET_TX_HOST,
                              t == NET_TX_HOST ? 0 : (uint16_t)(1u << (unsigned)t));
            g_tx[t].head = n->next;
            if (!g_tx[t].head) g_tx[t].tail = NULL;
            g_tx[t].bytes -= n->len;
            free(n);
        }
    }
}

void sh_script_net_drain(void)
{
    AcquireSRWLockExclusive(&g_net_lock);
    tx_drain_locked();
    ReleaseSRWLockExclusive(&g_net_lock);
}

uint32_t sh_script_net_queued_bytes(int target)
{
    uint32_t bytes;
    if (target < 0 || target >= NET_TX_TARGETS) return 0;
    AcquireSRWLockShared(&g_net_lock);
    bytes = g_tx[target].bytes;
    ReleaseSRWLockShared(&g_net_lock);
    return bytes;
}

int sh_script_net_effective_unacked(int queued_bytes, int queued_count, int queue_cap)
{
    if (queued_bytes < 0) queued_bytes = 0;
    if (queue_cap > 0 && queued_count >= queue_cap / 2)
        return queued_bytes < (int)SH_NET_UNACKED_LIMIT ? (int)SH_NET_UNACKED_LIMIT : queued_bytes;
    return queued_bytes;
}

/* One remote send (stock or custom) to the host (to_host) or the peers in `mask`, with local delivery for a stock
 * message. 1 when every connected target took it (on the wire or in its queue). */
static int net_submit(int stock, int msg_id, const uint8_t *data, size_t len, int also_local, int to_host,
                      uint16_t mask)
{
    uint16_t now_mask = 0;
    int ok = 1, all_now = 1;
    if (!g_ne || (stock ? !g_ne->send_reliable : !g_ne->send_custom)) return 0;
    if (!g_ne->peer_unacked) return tx_wire(stock, msg_id, data, (uint32_t)len, also_local, to_host, mask);
    AcquireSRWLockExclusive(&g_net_lock);
    tx_drain_locked();
    if (to_host) {
        if (tx_fits(NET_TX_HOST, (uint32_t)len)) {
            ReleaseSRWLockExclusive(&g_net_lock);
            return tx_wire(stock, msg_id, data, (uint32_t)len, 0, 1, 0);
        }
        ok = tx_unacked(NET_TX_HOST) >= 0 && tx_hold(NET_TX_HOST, stock, msg_id, data, (uint32_t)len);
        ReleaseSRWLockExclusive(&g_net_lock);
        return ok;
    }
    for (int p = 0; p < SH_NET_MAX_PEERS; p++) {
        if (!(mask & (uint16_t)(1u << (unsigned)p)) || tx_unacked(p) < 0) continue;
        if (tx_fits(p, (uint32_t)len)) now_mask |= (uint16_t)(1u << (unsigned)p);
        else { all_now = 0; if (!tx_hold(p, stock, msg_id, data, (uint32_t)len)) ok = 0; }
    }
    ReleaseSRWLockExclusive(&g_net_lock);
    /* Every connected target has room: the one call the engine makes for the whole mask. */
    if (all_now) return tx_wire(stock, msg_id, data, (uint32_t)len, also_local, 0, mask) && ok;
    if (now_mask || also_local)
        ok = tx_wire(stock, msg_id, data, (uint32_t)len, also_local, 0, now_mask) && ok;
    return ok;
}

/* ---- receive-side cap ------------------------------------------------------------------------------------- */

int sh_script_net_rx_admit(int peer, size_t len)
{
    uint64_t now = net_now_ms();
    int ok;
    net_rate_bucket *b;
    if (peer < 0 || peer >= SH_NET_MAX_PEERS) return 1;   /* local loopback is not a network sender */
    AcquireSRWLockExclusive(&g_net_lock);
    b = &g_rx_rate[peer];
    if (b->start_ms == 0 || now < b->start_ms || now - b->start_ms >= (uint64_t)SH_NET_RX_WINDOW_MS) {
        b->start_ms = now ? now : 1;
        b->bytes = 0;
    }
    ok = (uint64_t)b->bytes + len <= SH_NET_RX_BUDGET_BYTES;
    if (ok) b->bytes += (uint32_t)len;
    ReleaseSRWLockExclusive(&g_net_lock);
    return ok;
}

static int net_send_verified(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask)
{
    int mp;
    if (!valid_stock_opcode(msg_id) || !payload || len == 0 || len > SH_NET_MAX_PAYLOAD) return 0;
    if (!g_ne || !g_ne->send_reliable) return 0;
    if (sh_script_realm() == SH_API_REALM_CLIENT || (g_ne->is_host && !g_ne->is_host())) return 0;

    mp = (g_ne->is_multiplayer && g_ne->is_multiplayer()) ? 1 : 0;
    if (!mp) {
        /* Solo mode: never push bytes onto the wire; still honor local delivery. */
        peer_mask = 0;
        if (!also_local) return 1;
    }

    if (!also_local && peer_mask == 0) return 1;
    if (peer_mask == 0) return g_ne->send_reliable(msg_id, payload, len, 1, 0);
    return net_submit(1, msg_id, payload, len, also_local ? 1 : 0, 0, peer_mask);
}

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

/* ============================================================ custom 0x32 binary codec */

typedef struct net_buf_w {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      overflow;
} net_buf_w;

typedef struct net_buf_r {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
    int            err;
} net_buf_r;

static void net_err(char *err, size_t cap, const char *msg)
{
    if (err && cap > 0 && !err[0])
        _snprintf_s(err, cap, _TRUNCATE, "%s", msg ? msg : "invalid payload");
}

static int nbw_u8(net_buf_w *w, uint8_t v)
{
    if (w->overflow || w->pos + 1u > w->cap) { w->overflow = 1; return 0; }
    w->buf[w->pos++] = v;
    return 1;
}

static int nbw_u16(net_buf_w *w, uint16_t v)
{
    if (w->overflow || w->pos + 2u > w->cap) { w->overflow = 1; return 0; }
    w->buf[w->pos++] = (uint8_t)(v & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
    return 1;
}

static int nbw_bytes(net_buf_w *w, const void *src, size_t n)
{
    if (w->overflow || n > w->cap - w->pos) { w->overflow = 1; return 0; }
    if (n > 0) memcpy(w->buf + w->pos, src, n);
    w->pos += n;
    return 1;
}

static int nbr_u8(net_buf_r *r, uint8_t *out)
{
    if (r->err || r->pos + 1u > r->len) { r->err = 1; return 0; }
    *out = r->buf[r->pos++];
    return 1;
}

static int nbr_u16(net_buf_r *r, uint16_t *out)
{
    if (r->err || r->pos + 2u > r->len) { r->err = 1; return 0; }
    *out = (uint16_t)((uint16_t)r->buf[r->pos] | ((uint16_t)r->buf[r->pos + 1u] << 8));
    r->pos += 2u;
    return 1;
}

static int nbr_bytes(net_buf_r *r, void *dst, size_t n)
{
    if (r->err || n > r->len - r->pos) { r->err = 1; return 0; }
    if (n > 0 && dst) memcpy(dst, r->buf + r->pos, n);
    r->pos += n;
    return 1;
}

static int is_vec3_table(lua_State *L, int idx, float out[3])
{
    int have_x = 0, have_y = 0, have_z = 0;
    int count = 0;
    double x = 0, y = 0, z = 0;
    idx = lua_absindex(L, idx);
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING || lua_type(L, -1) != LUA_TNUMBER) {
            lua_pop(L, 2);
            return 0;
        }
        {
            const char *k = lua_tostring(L, -2);
            double v = (double)lua_tonumber(L, -1);
            if (!isfinite(v)) { lua_pop(L, 2); return 0; }
            if (k && k[0] == 'x' && k[1] == '\0') { have_x = 1; x = v; }
            else if (k && k[0] == 'y' && k[1] == '\0') { have_y = 1; y = v; }
            else if (k && k[0] == 'z' && k[1] == '\0') { have_z = 1; z = v; }
            else { lua_pop(L, 2); return 0; }
        }
        count++;
        lua_pop(L, 1);
    }
    if (count == 3 && have_x && have_y && have_z) {
        out[0] = (float)x;
        out[1] = (float)y;
        out[2] = (float)z;
        return 1;
    }
    return 0;
}

static int encode_lua_val(lua_State *L, int idx, net_buf_w *w, int depth, char *err, size_t err_cap)
{
    int t;
    idx = lua_absindex(L, idx);
    t = lua_type(L, idx);
    if (!lua_checkstack(L, 6)) {
        net_err(err, err_cap, "Lua stack overflow while encoding payload");
        return 0;
    }
    switch (t) {
    case LUA_TNONE:
    case LUA_TNIL:
        if (!nbw_u8(w, SH_NET_TAG_NIL)) goto overflow;
        return 1;
    case LUA_TBOOLEAN:
        if (!nbw_u8(w, lua_toboolean(L, idx) ? SH_NET_TAG_TRUE : SH_NET_TAG_FALSE)) goto overflow;
        return 1;
    case LUA_TNUMBER: {
        if (lua_isinteger(L, idx)) {
            int64_t iv = (int64_t)lua_tointeger(L, idx);
            if (!nbw_u8(w, SH_NET_TAG_INT) || !nbw_bytes(w, &iv, sizeof iv)) goto overflow;
        } else {
            double d = (double)lua_tonumber(L, idx);
            if (!nbw_u8(w, SH_NET_TAG_NUMBER) || !nbw_bytes(w, &d, sizeof d)) goto overflow;
        }
        return 1;
    }
    case LUA_TSTRING: {
        size_t slen = 0;
        const char *s = lua_tolstring(L, idx, &slen);
        if (slen > SH_NET_MAX_STRING_LEN) {
            net_err(err, err_cap, "payload string exceeds maximum 512 bytes");
            return 0;
        }
        if (!nbw_u8(w, SH_NET_TAG_STRING) || !nbw_u16(w, (uint16_t)slen) || !nbw_bytes(w, s, slen))
            goto overflow;
        return 1;
    }
    case LUA_TTABLE: {
        float vec[3];
        size_t count = 0;
        if (is_vec3_table(L, idx, vec)) {
            if (!nbw_u8(w, SH_NET_TAG_VEC3) || !nbw_bytes(w, vec, sizeof vec)) goto overflow;
            return 1;
        }
        if (depth + 1 > SH_NET_MAX_TABLE_DEPTH) {
            net_err(err, err_cap, "payload table exceeds maximum nesting depth of 4");
            return 0;
        }
        /* Count entries first so the wire framing is self-delimited. */
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            int kt = lua_type(L, -2);
            if (kt != LUA_TNUMBER && kt != LUA_TSTRING && kt != LUA_TBOOLEAN) {
                lua_pop(L, 2);
                net_err(err, err_cap, "payload table keys must be numbers, strings, or booleans");
                return 0;
            }
            count++;
            lua_pop(L, 1);
            if (count > SH_NET_MAX_TABLE_ENTRIES) {
                lua_pop(L, 1);
                net_err(err, err_cap, "payload table exceeds maximum 128 entries");
                return 0;
            }
        }
        if (!nbw_u8(w, SH_NET_TAG_TABLE) || !nbw_u16(w, (uint16_t)count)) goto overflow;
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            if (!encode_lua_val(L, -2, w, depth + 1, err, err_cap) ||
                !encode_lua_val(L, -1, w, depth + 1, err, err_cap)) {
                lua_pop(L, 2);
                return 0;
            }
            lua_pop(L, 1);
        }
        return 1;
    }
    default:
        if (err && err_cap > 0 && !err[0])
            _snprintf_s(err, err_cap, _TRUNCATE, "payload contains unsupported type %s", lua_typename(L, t));
        return 0;
    }
overflow:
    net_err(err, err_cap, "payload exceeds maximum 1024-byte packet size");
    return 0;
}

static int validate_typed_val(net_buf_r *r, int depth)
{
    uint8_t tag = 0;
    if (!nbr_u8(r, &tag)) return 0;
    switch (tag) {
    case SH_NET_TAG_NIL:
    case SH_NET_TAG_FALSE:
    case SH_NET_TAG_TRUE:
        return 1;
    case SH_NET_TAG_NUMBER:
    case SH_NET_TAG_INT:
        return nbr_bytes(r, NULL, sizeof(double));
    case SH_NET_TAG_STRING: {
        uint16_t slen = 0;
        if (!nbr_u16(r, &slen) || slen > SH_NET_MAX_STRING_LEN) { r->err = 1; return 0; }
        return nbr_bytes(r, NULL, slen);
    }
    case SH_NET_TAG_VEC3:
        return nbr_bytes(r, NULL, 3u * sizeof(float));
    case SH_NET_TAG_TABLE: {
        uint16_t count = 0, i;
        if (depth + 1 > SH_NET_MAX_TABLE_DEPTH) { r->err = 1; return 0; }
        if (!nbr_u16(r, &count) || count > SH_NET_MAX_TABLE_ENTRIES) { r->err = 1; return 0; }
        for (i = 0; i < count; i++) {
            uint8_t ktag;
            if (r->pos >= r->len) { r->err = 1; return 0; }
            ktag = r->buf[r->pos];
            if (ktag != SH_NET_TAG_FALSE && ktag != SH_NET_TAG_TRUE &&
                ktag != SH_NET_TAG_NUMBER && ktag != SH_NET_TAG_INT && ktag != SH_NET_TAG_STRING) {
                r->err = 1;
                return 0;
            }
            if (!validate_typed_val(r, depth + 1)) return 0;
            if (!validate_typed_val(r, depth + 1)) return 0;
        }
        return 1;
    }
    default:
        r->err = 1;
        return 0;
    }
}

static int decode_lua_val(lua_State *L, net_buf_r *r, int depth)
{
    uint8_t tag = 0;
    if (!lua_checkstack(L, 8)) return 0;
    if (!nbr_u8(r, &tag)) return 0;
    switch (tag) {
    case SH_NET_TAG_NIL:
        lua_pushnil(L);
        return 1;
    case SH_NET_TAG_FALSE:
        lua_pushboolean(L, 0);
        return 1;
    case SH_NET_TAG_TRUE:
        lua_pushboolean(L, 1);
        return 1;
    case SH_NET_TAG_NUMBER: {
        double d = 0.0;
        if (!nbr_bytes(r, &d, sizeof d)) return 0;
        lua_pushnumber(L, (lua_Number)d);
        return 1;
    }
    case SH_NET_TAG_INT: {
        int64_t iv = 0;
        if (!nbr_bytes(r, &iv, sizeof iv)) return 0;
        lua_pushinteger(L, (lua_Integer)iv);
        return 1;
    }
    case SH_NET_TAG_STRING: {
        uint16_t slen = 0;
        const char *ptr;
        if (!nbr_u16(r, &slen) || slen > SH_NET_MAX_STRING_LEN || slen > r->len - r->pos) {
            r->err = 1;
            return 0;
        }
        ptr = (const char *)(r->buf + r->pos);
        r->pos += slen;
        lua_pushlstring(L, ptr, slen);
        return 1;
    }
    case SH_NET_TAG_VEC3: {
        float vec[3] = { 0, 0, 0 };
        if (!nbr_bytes(r, vec, sizeof vec)) return 0;
        sh_script_api_push_vec(L, vec);
        return 1;
    }
    case SH_NET_TAG_TABLE: {
        uint16_t count = 0, i;
        int base = lua_gettop(L);
        if (depth + 1 > SH_NET_MAX_TABLE_DEPTH) { r->err = 1; return 0; }
        if (!nbr_u16(r, &count) || count > SH_NET_MAX_TABLE_ENTRIES) { r->err = 1; return 0; }
        lua_createtable(L, 0, (int)count);
        for (i = 0; i < count; i++) {
            int kt;
            if (!decode_lua_val(L, r, depth + 1)) { lua_settop(L, base); return 0; }
            kt = lua_type(L, -1);
            if (kt != LUA_TNUMBER && kt != LUA_TSTRING && kt != LUA_TBOOLEAN) {
                lua_settop(L, base);
                r->err = 1;
                return 0;
            }
            if (kt == LUA_TNUMBER) {
                double kd = (double)lua_tonumber(L, -1);
                if (kd != kd) { lua_settop(L, base); r->err = 1; return 0; }
            }
            if (!decode_lua_val(L, r, depth + 1)) { lua_settop(L, base); return 0; }
            lua_rawset(L, -3);
        }
        return 1;
    }
    default:
        r->err = 1;
        return 0;
    }
}

int sh_net_custom_parse_header(const uint8_t *pkt, size_t len, sh_net_custom_hdr *out)
{
    net_buf_r r;
    uint8_t m0 = 0, m1 = 0, ver = 0, subop = 0, salt_len = 0, chan_len = 0;
    size_t i;
    if (out) memset(out, 0, sizeof *out);
    if (!pkt || len < 6u || len > SH_NET_CUSTOM_MAX_PACKET) return 0;
    r.buf = pkt;
    r.len = len;
    r.pos = 0;
    r.err = 0;

    if (!nbr_u8(&r, &m0) || !nbr_u8(&r, &m1) || !nbr_u8(&r, &ver) || !nbr_u8(&r, &subop)) return 0;
    if (m0 != SH_NET_CUSTOM_MAGIC_0 || m1 != SH_NET_CUSTOM_MAGIC_1 || ver != SH_NET_CUSTOM_VERSION) return 0;
    if (subop != SH_NET_SUBOP_MSG && subop != SH_NET_SUBOP_VAR_SET && subop != SH_NET_SUBOP_VAR_SYNC) return 0;

    if (!nbr_u8(&r, &salt_len) || salt_len == 0 || salt_len > SH_NET_MAX_SALT_LEN) return 0;
    if (r.pos + salt_len > r.len) return 0;
    if (out) {
        out->version = ver;
        out->subop = subop;
        for (i = 0; i < salt_len; i++) {
            char c = (char)r.buf[r.pos + i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            out->salt[i] = c;
        }
        out->salt[salt_len] = '\0';
    }
    r.pos += salt_len;

    if (subop == SH_NET_SUBOP_MSG || subop == SH_NET_SUBOP_VAR_SET) {
        if (!nbr_u8(&r, &chan_len) || chan_len == 0 || chan_len > SH_NET_MAX_CHANNEL_LEN) return 0;
        if (r.pos + chan_len >= r.len) return 0; /* must have >= 1 byte typed payload */
        if (out) {
            memcpy(out->channel, r.buf + r.pos, chan_len);
            out->channel[chan_len] = '\0';
        }
        r.pos += chan_len;
    } else {
        if (r.pos >= r.len) return 0; /* must have pair_count byte */
    }
    if (out) out->payload_off = r.pos;
    return 1;
}

int sh_net_custom_encode_lua(lua_State *L, int val_idx, uint8_t subop,
                             const char *salt, const char *channel,
                             uint8_t *out_buf, size_t out_cap, size_t *out_len,
                             char *err_out, size_t err_cap)
{
    net_buf_w w;
    size_t salt_len, chan_len, i;
    char low_salt[SH_NET_MAX_SALT_LEN + 1];
    if (out_len) *out_len = 0;
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!L || !out_buf || !salt || !channel) { net_err(err_out, err_cap, "invalid arguments"); return 0; }
    if (subop != SH_NET_SUBOP_MSG && subop != SH_NET_SUBOP_VAR_SET) { net_err(err_out, err_cap, "invalid sub-opcode"); return 0; }

    salt_len = strlen(salt);
    chan_len = strlen(channel);
    if (salt_len == 0 || salt_len > SH_NET_MAX_SALT_LEN) { net_err(err_out, err_cap, "invalid mod salt"); return 0; }
    if (chan_len == 0 || chan_len > SH_NET_MAX_CHANNEL_LEN) { net_err(err_out, err_cap, "channel name must be 1..64 bytes"); return 0; }
    for (i = 0; i < salt_len; i++) {
        char c = salt[i];
        low_salt[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    low_salt[salt_len] = '\0';

    if (out_cap > SH_NET_CUSTOM_MAX_PACKET) out_cap = SH_NET_CUSTOM_MAX_PACKET;
    w.buf = out_buf;
    w.cap = out_cap;
    w.pos = 0;
    w.overflow = 0;

    if (!nbw_u8(&w, SH_NET_CUSTOM_MAGIC_0) ||
        !nbw_u8(&w, SH_NET_CUSTOM_MAGIC_1) ||
        !nbw_u8(&w, SH_NET_CUSTOM_VERSION) ||
        !nbw_u8(&w, subop) ||
        !nbw_u8(&w, (uint8_t)salt_len) ||
        !nbw_bytes(&w, low_salt, salt_len) ||
        !nbw_u8(&w, (uint8_t)chan_len) ||
        !nbw_bytes(&w, channel, chan_len)) {
        net_err(err_out, err_cap, "packet header exceeds buffer capacity");
        return 0;
    }
    if (!encode_lua_val(L, val_idx, &w, 0, err_out, err_cap)) return 0;
    if (w.overflow || w.pos > SH_NET_CUSTOM_MAX_PACKET) {
        net_err(err_out, err_cap, "payload exceeds maximum 1024-byte packet size");
        return 0;
    }
    if (out_len) *out_len = w.pos;
    return 1;
}

int sh_net_custom_decode_lua(lua_State *L, const uint8_t *pkt, size_t len, sh_net_custom_hdr *out_hdr)
{
    sh_net_custom_hdr hdr;
    net_buf_r r;
    int base;
    if (!L || !sh_net_custom_parse_header(pkt, len, &hdr)) return 0;
    if (hdr.subop != SH_NET_SUBOP_MSG && hdr.subop != SH_NET_SUBOP_VAR_SET) return 0;
    r.buf = pkt;
    r.len = len;
    r.pos = hdr.payload_off;
    r.err = 0;
    base = lua_gettop(L);
    if (!decode_lua_val(L, &r, 0) || r.err || r.pos != r.len) {
        lua_settop(L, base);
        return 0;
    }
    if (out_hdr) *out_hdr = hdr;
    return 1;
}

/* ============================================================ mod-scoped var store & listeners */

static void net_var_store_set(const char *salt, const char *key, const uint8_t *val, size_t val_len)
{
    int i, free_slot = -1;
    int clear = (!val || val_len == 0 || (val_len == 1u && val[0] == SH_NET_TAG_NIL));
    if (!salt || !salt[0] || !key || !key[0] || val_len > SH_NET_CUSTOM_MAX_PACKET) return;

    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nvars; i++) {
        if (!g_vars[i].used) {
            if (free_slot < 0) free_slot = i;
            continue;
        }
        if (!_stricmp(g_vars[i].salt, salt) && !strcmp(g_vars[i].key, key)) {
            if (clear) {
                g_vars[i].used = 0;
                g_vars[i].val_len = 0;
            } else {
                memcpy(g_vars[i].val, val, val_len);
                g_vars[i].val_len = val_len;
            }
            ReleaseSRWLockExclusive(&g_net_lock);
            return;
        }
    }
    if (clear) {
        ReleaseSRWLockExclusive(&g_net_lock);
        return;
    }
    if (free_slot < 0) {
        if (g_nvars >= NET_MAX_VARS) {
            ReleaseSRWLockExclusive(&g_net_lock);
            return;
        }
        if (g_nvars == g_cvars) {
            int cap = g_cvars ? g_cvars * 2 : 32;
            net_var_entry *grown;
            if (cap > NET_MAX_VARS) cap = NET_MAX_VARS;
            grown = (net_var_entry *)realloc(g_vars, (size_t)cap * sizeof *grown);
            if (!grown) { ReleaseSRWLockExclusive(&g_net_lock); return; }
            g_vars = grown;
            g_cvars = cap;
        }
        free_slot = g_nvars++;
    }
    memset(&g_vars[free_slot], 0, sizeof g_vars[free_slot]);
    g_vars[free_slot].used = 1;
    _snprintf_s(g_vars[free_slot].salt, sizeof g_vars[free_slot].salt, _TRUNCATE, "%s", salt);
    _snprintf_s(g_vars[free_slot].key, sizeof g_vars[free_slot].key, _TRUNCATE, "%s", key);
    memcpy(g_vars[free_slot].val, val, val_len);
    g_vars[free_slot].val_len = val_len;
    ReleaseSRWLockExclusive(&g_net_lock);
}

static int net_var_store_get(const char *salt, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    int i, found = 0;
    if (out_len) *out_len = 0;
    if (!salt || !key || !out) return 0;
    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < g_nvars; i++) {
        if (g_vars[i].used && !_stricmp(g_vars[i].salt, salt) && !strcmp(g_vars[i].key, key)) {
            if (g_vars[i].val_len <= cap) {
                memcpy(out, g_vars[i].val, g_vars[i].val_len);
                if (out_len) *out_len = g_vars[i].val_len;
                found = 1;
            }
            break;
        }
    }
    ReleaseSRWLockShared(&g_net_lock);
    return found;
}

static void listener_remove_by_id(uint32_t id, lua_State *clear_L)
{
    int i;
    if (!id) return;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nlisteners; i++) {
        if (g_listeners[i].id == id) {
            if (!clear_L) clear_L = g_listeners[i].L;
            memset(&g_listeners[i], 0, sizeof g_listeners[i]);
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_net_lock);
    if (clear_L) {
        if (lua_getfield(clear_L, LUA_REGISTRYINDEX, SHS_REG_NET_CBS) == LUA_TTABLE) {
            lua_pushnil(clear_L);
            lua_rawseti(clear_L, -2, (lua_Integer)id);
        }
        lua_pop(clear_L, 1);
    }
}

static void listener_remove_all_for_state(lua_State *L)
{
    int i;
    if (!L) return;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nlisteners; i++) {
        if (g_listeners[i].id && g_listeners[i].L == L)
            memset(&g_listeners[i], 0, sizeof g_listeners[i]);
    }
    ReleaseSRWLockExclusive(&g_net_lock);
}

static uint32_t listener_add(lua_State *L, int is_var, const char *salt, const char *key, int fn_idx)
{
    int i, slot = -1;
    uint32_t id;
    lua_State *main_L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    main_L = lua_tothread(L, -1);
    lua_pop(L, 1);
    if (!main_L) main_L = L;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nlisteners; i++) {
        if (!g_listeners[i].id) { slot = i; break; }
    }
    if (slot < 0) {
        if (g_nlisteners == g_clisteners) {
            int cap = g_clisteners ? g_clisteners * 2 : 32;
            net_listener *grown = (net_listener *)realloc(g_listeners, (size_t)cap * sizeof *grown);
            if (!grown) { ReleaseSRWLockExclusive(&g_net_lock); return 0; }
            g_listeners = grown;
            g_clisteners = cap;
        }
        slot = g_nlisteners++;
    }
    id = g_next_listener_id++;
    if (!id) id = g_next_listener_id++;
    memset(&g_listeners[slot], 0, sizeof g_listeners[slot]);
    g_listeners[slot].id = id;
    g_listeners[slot].is_var = is_var ? 1 : 0;
    _snprintf_s(g_listeners[slot].salt, sizeof g_listeners[slot].salt, _TRUNCATE, "%s", salt);
    _snprintf_s(g_listeners[slot].key, sizeof g_listeners[slot].key, _TRUNCATE, "%s", key);
    g_listeners[slot].L = main_L;
    ReleaseSRWLockExclusive(&g_net_lock);

    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_NET_CBS) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_NET_CBS);
    }
    lua_pushvalue(L, fn_idx);
    lua_rawseti(L, -2, (lua_Integer)id);
    lua_pop(L, 1);
    return id;
}

typedef struct net_dispatch_ctx {
    uint32_t       listener_id;
    int            is_var;
    int            sender_peer;
    const char    *channel;
    const uint8_t *val_bytes;
    size_t         val_len;
} net_dispatch_ctx;

static int net_dispatch_job(lua_State *L)
{
    const net_dispatch_ctx *ctx = (const net_dispatch_ctx *)lua_touserdata(L, 1);
    net_buf_r r;
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_NET_CBS) != LUA_TTABLE) {
        lua_pop(L, 1);
        return 0;
    }
    if (lua_rawgeti(L, -1, (lua_Integer)ctx->listener_id) != LUA_TFUNCTION) {
        lua_pop(L, 2);
        return 0;
    }
    lua_remove(L, -2); /* drop registry table, keep callback fn */

    r.buf = ctx->val_bytes;
    r.len = ctx->val_len;
    r.pos = 0;
    r.err = 0;
    if (ctx->is_var) {
        /* fn(value, key) */
        if (!decode_lua_val(L, &r, 0) || r.err || r.pos != r.len) {
            lua_pop(L, 1);
            return 0;
        }
        lua_pushstring(L, ctx->channel);
        lua_call(L, 2, 0);
    } else {
        /* fn(sender_peer, payload, channel) */
        lua_pushinteger(L, (lua_Integer)ctx->sender_peer);
        if (!decode_lua_val(L, &r, 0) || r.err || r.pos != r.len) {
            lua_pop(L, 2);
            return 0;
        }
        lua_pushstring(L, ctx->channel);
        lua_call(L, 3, 0);
    }
    return 0;
}

static void dispatch_listeners(int is_var, int sender_peer, const char *salt, const char *key,
                               const uint8_t *val_bytes, size_t val_len)
{
    uint32_t ids[64];
    lua_State *states[64];
    int n = 0, i;
    if (t_net_dispatch_depth >= NET_MAX_DISPATCH_DEP) return;
    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < g_nlisteners && n < 64; i++) {
        if (g_listeners[i].id &&
            g_listeners[i].is_var == is_var &&
            !_stricmp(g_listeners[i].salt, salt) &&
            !strcmp(g_listeners[i].key, key)) {
            ids[n] = g_listeners[i].id;
            states[n] = g_listeners[i].L;
            n++;
        }
    }
    ReleaseSRWLockShared(&g_net_lock);

    t_net_dispatch_depth++;
    for (i = 0; i < n; i++) {
        net_dispatch_ctx ctx;
        /* Verify listener was not removed by an earlier handler. */
        int still_live = 0, j;
        AcquireSRWLockShared(&g_net_lock);
        for (j = 0; j < g_nlisteners; j++) {
            if (g_listeners[j].id == ids[i] && g_listeners[j].L == states[i]) {
                still_live = 1;
                break;
            }
        }
        ReleaseSRWLockShared(&g_net_lock);
        if (!still_live) continue;

        ctx.listener_id = ids[i];
        ctx.is_var = is_var;
        ctx.sender_peer = sender_peer;
        ctx.channel = key;
        ctx.val_bytes = val_bytes;
        ctx.val_len = val_len;
        (void)sh_script_call_on_state(states[i], net_dispatch_job, &ctx);
    }
    t_net_dispatch_depth--;
}

static int validate_and_apply_var_sync(const char *salt, const uint8_t *pkt, size_t len, size_t off, int apply)
{
    net_buf_r r;
    uint8_t pair_count = 0, i;
    r.buf = pkt;
    r.len = len;
    r.pos = off;
    r.err = 0;
    if (!nbr_u8(&r, &pair_count) || pair_count > NET_MAX_SYNC_PAIRS) return 0;
    for (i = 0; i < pair_count; i++) {
        uint8_t klen = 0;
        char key[SH_NET_MAX_CHANNEL_LEN + 1];
        size_t val_start;
        if (!nbr_u8(&r, &klen) || klen == 0 || klen > SH_NET_MAX_CHANNEL_LEN) return 0;
        if (!nbr_bytes(&r, key, klen)) return 0;
        key[klen] = '\0';
        val_start = r.pos;
        if (!validate_typed_val(&r, 0)) return 0;
        if (apply) net_var_store_set(salt, key, r.buf + val_start, r.pos - val_start);
    }
    return !r.err && r.pos == r.len;
}

static int net_is_client_now(void);
static int net_from_host(int sender_peer);

/* The two supported Windows renderers use the same little-endian 32-bit
 * fields. No engine pointers, Lua values or struct padding go on the wire. */
typedef char mag_wire_size[sizeof(sh_mag_message) == 36 ? 1 : -1];

static int mag_frame(const uint8_t *data, size_t len)
{
    return len == 5 + sizeof(sh_mag_message) && data[0] == SH_NET_CUSTOM_MAGIC_0 &&
           data[1] == SH_NET_CUSTOM_MAGIC_1 && data[2] == SH_NET_CUSTOM_VERSION &&
           data[3] == SH_NET_SUBOP_MAGAZINE && data[4] == 0;
}

static void dispatch_rx_packet(const net_rx_pkt *pkt)
{
    sh_net_custom_hdr hdr;
    if (mag_frame(pkt->data, pkt->len)) {
        sh_mag_message m;
        memcpy(&m, pkt->data + 5, sizeof m);
        if (sh_mag_valid(&m, net_is_client_now(), net_from_host(pkt->sender_peer))) {
#ifndef SH_SCRIPT_PURE
            sh_weapon_receive_magazine(pkt->sender_peer, &m);
#endif
        }
        return;
    }
    if (!sh_net_custom_parse_header(pkt->data, pkt->len, &hdr)) return;
    if (hdr.subop == SH_NET_SUBOP_MSG) {
        dispatch_listeners(0, pkt->sender_peer, hdr.salt, hdr.channel,
                           pkt->data + hdr.payload_off, pkt->len - hdr.payload_off);
    } else if (hdr.subop == SH_NET_SUBOP_VAR_SET) {
        dispatch_listeners(1, pkt->sender_peer, hdr.salt, hdr.channel,
                           pkt->data + hdr.payload_off, pkt->len - hdr.payload_off);
    } else if (hdr.subop == SH_NET_SUBOP_VAR_SYNC) {
        net_buf_r r;
        uint8_t pair_count = 0, i;
        r.buf = pkt->data;
        r.len = pkt->len;
        r.pos = hdr.payload_off;
        r.err = 0;
        if (!nbr_u8(&r, &pair_count) || pair_count > NET_MAX_SYNC_PAIRS) return;
        for (i = 0; i < pair_count; i++) {
            uint8_t klen = 0;
            char key[SH_NET_MAX_CHANNEL_LEN + 1];
            size_t val_start;
            if (!nbr_u8(&r, &klen) || klen == 0 || klen > SH_NET_MAX_CHANNEL_LEN) return;
            if (!nbr_bytes(&r, key, klen)) return;
            key[klen] = '\0';
            val_start = r.pos;
            if (!validate_typed_val(&r, 0)) return;
            dispatch_listeners(1, pkt->sender_peer, hdr.salt, key, r.buf + val_start, r.pos - val_start);
        }
    }
}

void sh_script_net_pump(void)
{
    sh_script_net_drain();
    if (!sh_script_on_owner_thread() || !sh_script_started()) return;
    if (t_net_dispatch_depth >= NET_MAX_DISPATCH_DEP) return;

    for (;;) {
        net_rx_pkt item;
        int have = 0;
        AcquireSRWLockExclusive(&g_net_lock);
        if (g_rx_queue && g_rx_count > 0) {
            item = g_rx_queue[g_rx_head];
            g_rx_head = (g_rx_head + 1) % NET_MAX_RX_QUEUE;
            g_rx_count--;
            have = 1;
        }
        ReleaseSRWLockExclusive(&g_net_lock);
        if (!have) break;
        dispatch_rx_packet(&item);
    }
}

/* Replicated variables are the host's: a write is accepted only from the host's peer index in this peer's lobby
 * (a host has none, so it accepts no remote write). */
static int net_from_host(int sender_peer)
{
    int host = (g_ne && g_ne->host_peer) ? g_ne->host_peer() : -1;
    return host >= 0 && sender_peer == host;
}

int sh_script_net_receive_raw(int sender_peer, const uint8_t *pkt, size_t len)
{
    sh_net_custom_hdr hdr;
    if (!pkt) return 0;
    if (mag_frame(pkt, len)) {
        sh_mag_message m;
        if (sender_peer < 0 || sender_peer >= SH_NET_MAX_PEERS) return 0;
        memcpy(&m, pkt + 5, sizeof m);
        if (!sh_mag_valid(&m, net_is_client_now(), net_from_host(sender_peer))) return 0;
    } else if (!sh_net_custom_parse_header(pkt, len, &hdr)) return 0;
    else if (hdr.subop == SH_NET_SUBOP_MSG || hdr.subop == SH_NET_SUBOP_VAR_SET) {
        net_buf_r r;
        r.buf = pkt;
        r.len = len;
        r.pos = hdr.payload_off;
        r.err = 0;
        if (!validate_typed_val(&r, 0) || r.err || r.pos != r.len) return 0;
        if (hdr.subop == SH_NET_SUBOP_VAR_SET) {
            if (!net_from_host(sender_peer)) return 0;
            net_var_store_set(hdr.salt, hdr.channel, pkt + hdr.payload_off, len - hdr.payload_off);
        }
    } else if (hdr.subop == SH_NET_SUBOP_VAR_SYNC) {
        if (!net_from_host(sender_peer)) return 0;
        if (!validate_and_apply_var_sync(hdr.salt, pkt, len, hdr.payload_off, 0)) return 0;
        (void)validate_and_apply_var_sync(hdr.salt, pkt, len, hdr.payload_off, 1);
    } else {
        return 0;
    }

    AcquireSRWLockExclusive(&g_net_lock);
    if (!g_rx_queue) {
        g_rx_queue = (net_rx_pkt *)calloc(NET_MAX_RX_QUEUE, sizeof *g_rx_queue);
    }
    if (g_rx_queue && g_rx_count < NET_MAX_RX_QUEUE) {
        int tail = (g_rx_head + g_rx_count) % NET_MAX_RX_QUEUE;
        g_rx_queue[tail].sender_peer = sender_peer;
        g_rx_queue[tail].len = len;
        memcpy(g_rx_queue[tail].data, pkt, len);
        g_rx_count++;
    }
    ReleaseSRWLockExclusive(&g_net_lock);

    if (sh_script_on_owner_thread() && sh_script_started() &&
        t_net_dispatch_depth < NET_MAX_DISPATCH_DEP) {
        sh_script_net_pump();
    }
    return 1;
}

int sh_script_net_handle_reliable_msg(int sender_peer, sh_net_bitmsg *msg)
{
    const uint8_t *raw;
    size_t rem;
    if (!msg || !msg->read_data || msg->read_bit != 0) return 0;
    if (msg->read_count < 0 || msg->read_count >= msg->cur_size) return 0;
    if (msg->read_data[msg->read_count] != SH_NET_WIRE_CUSTOM) return 0;

    raw = msg->read_data + msg->read_count + 1;
    rem = (size_t)(msg->cur_size - msg->read_count - 1);
    if (rem < 6u || rem > SH_NET_CUSTOM_MAX_PACKET) return 0;
    if (raw[0] != SH_NET_CUSTOM_MAGIC_0 || raw[1] != SH_NET_CUSTOM_MAGIC_1) return 0;

    msg->read_count = msg->cur_size;
    /* Past the sender's receive budget the frame is dropped (and still consumed: vanilla ignores 0x32). */
    if (!sh_script_net_rx_admit(sender_peer, rem + 1u)) return 1;
    {
        size_t body_len = 0;
        const uint8_t *body = sh_net_product_body(raw, rem, &body_len);
        if (body) {
            sh_net_product_fn fn = g_product_fn;
            if (fn) fn(sender_peer, body, body_len);
            return 1;
        }
    }
    if (rem == 6u && raw[2] == SH_NET_CUSTOM_VERSION &&
        raw[3] == SH_NET_SUBOP_INPUT_MODS && raw[4] == 0) {
        if (sender_peer >= 0 && sender_peer < SH_NET_MAX_PEERS && !net_is_client_now()) {
            AcquireSRWLockExclusive(&g_net_lock);
            g_peer_input_mods[sender_peer] = (uint8_t)(raw[5] & SH_NET_MOD_ALL);
            ReleaseSRWLockExclusive(&g_net_lock);
        }
        return 1;
    }
    (void)sh_script_net_receive_raw(sender_peer, raw, rem);
    return 1;
}

size_t sh_net_product_frame(uint8_t *out, size_t cap, const uint8_t *body, size_t len)
{
    if (!out || !body || len == 0 || len > SH_NET_PRODUCT_MAX_BODY || cap < len + 5u) return 0;
    out[0] = SH_NET_CUSTOM_MAGIC_0;
    out[1] = SH_NET_CUSTOM_MAGIC_1;
    out[2] = SH_NET_CUSTOM_VERSION;
    out[3] = SH_NET_SUBOP_PRODUCT;
    out[4] = 0;   /* scope 0: no mod salt */
    memcpy(out + 5, body, len);
    return len + 5u;
}

const uint8_t *sh_net_product_body(const uint8_t *pkt, size_t len, size_t *body_len)
{
    if (body_len) *body_len = 0;
    if (!pkt || len < 6u || len > 5u + SH_NET_PRODUCT_MAX_BODY) return NULL;
    if (pkt[0] != SH_NET_CUSTOM_MAGIC_0 || pkt[1] != SH_NET_CUSTOM_MAGIC_1 || pkt[2] != SH_NET_CUSTOM_VERSION ||
        pkt[3] != SH_NET_SUBOP_PRODUCT || pkt[4] != 0)
        return NULL;
    if (body_len) *body_len = len - 5u;
    return pkt + 5;
}

void sh_script_net_set_product_receiver(sh_net_product_fn fn) { g_product_fn = fn; }

static void net_ensure_recv_hook(void);
static int net_send_custom_wire(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask);

int sh_script_net_magazine(int peer, const sh_mag_message *message)
{
    uint8_t pkt[5 + sizeof *message] = {
        SH_NET_CUSTOM_MAGIC_0, SH_NET_CUSTOM_MAGIC_1, SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_MAGAZINE, 0
    };
    int client = net_is_client_now();
    if (!message || !g_ne || !g_ne->is_multiplayer || !g_ne->is_multiplayer()) return 0;
    if (!client && (peer < 0 || peer >= SH_NET_MAX_PEERS)) return 0;
    if (!sh_mag_valid(message, !client, !client)) return 0;
    net_ensure_recv_hook();
    memcpy(pkt + 5, message, sizeof *message);
    return net_send_custom_wire(pkt, sizeof pkt, client, client ? 0 : (uint16_t)(1u << peer));
}

int sh_script_net_send_input_mods(uint8_t mod_mask)
{
    uint8_t pkt[6];
    if (!net_is_client_now()) return 0;
    if (!g_ne || !g_ne->send_custom) return 0;
    if (g_ne->is_multiplayer && !g_ne->is_multiplayer()) return 0;
    net_ensure_recv_hook();
    pkt[0] = SH_NET_CUSTOM_MAGIC_0;
    pkt[1] = SH_NET_CUSTOM_MAGIC_1;
    pkt[2] = SH_NET_CUSTOM_VERSION;
    pkt[3] = SH_NET_SUBOP_INPUT_MODS;
    pkt[4] = 0;
    pkt[5] = (uint8_t)(mod_mask & SH_NET_MOD_ALL);
    return net_send_custom_wire(pkt, sizeof pkt, 1, 0);
}

uint8_t sh_script_net_peer_input_mods(int peer)
{
    uint8_t mask = 0;
    if (peer < 0 || peer >= SH_NET_MAX_PEERS) return 0;
    AcquireSRWLockShared(&g_net_lock);
    mask = g_peer_input_mods[peer];
    ReleaseSRWLockShared(&g_net_lock);
    return mask;
}

int sh_script_net_player_peer(void *player)
{
    uint16_t mask = 0;
    int is_local = 0, peer = -2;
    if (!player || !g_ne || !g_ne->player_target) return -2;
    if (!g_ne->player_target(player, &mask, &is_local, &peer)) return -2;
    if (is_local) return -1;
    return (peer >= 0 && peer < SH_NET_MAX_PEERS) ? peer : -2;
}

void sh_script_net_ensure_recv(void)
{
    net_ensure_recv_hook();
}

static int net_send_custom_wire(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask)
{
    int mp;
    if (!pkt || len < 6u || len > SH_NET_CUSTOM_MAX_PACKET) return 0;
    mp = (g_ne && g_ne->is_multiplayer && g_ne->is_multiplayer()) ? 1 : 0;
    if (!to_host && !mp) {
        /* Solo host: no remote peers on the wire. */
        return 1;
    }
    if (!g_ne || !g_ne->send_custom) return 0;
    return net_submit(0, 0, pkt, len, 0, to_host ? 1 : 0, peer_mask);
}

int sh_script_net_sync_vars(const char *salt, uint16_t peer_mask)
{
    uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET];
    net_buf_w w;
    size_t salt_len, count_pos;
    uint8_t pair_count = 0;
    int i, sent_any = 1;
    char low_salt[SH_NET_MAX_SALT_LEN + 1];
    if (!salt || !salt[0] || peer_mask == 0) return 0;
    salt_len = strlen(salt);
    if (salt_len > SH_NET_MAX_SALT_LEN) return 0;
    for (i = 0; i < (int)salt_len; i++) {
        char c = salt[i];
        low_salt[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    low_salt[salt_len] = '\0';

    /* Snapshot matching var entries under lock, then pack into <=1024 B VAR_SYNC packets. */
    w.buf = pkt; w.cap = sizeof pkt; w.pos = 0; w.overflow = 0;
    nbw_u8(&w, SH_NET_CUSTOM_MAGIC_0);
    nbw_u8(&w, SH_NET_CUSTOM_MAGIC_1);
    nbw_u8(&w, SH_NET_CUSTOM_VERSION);
    nbw_u8(&w, SH_NET_SUBOP_VAR_SYNC);
    nbw_u8(&w, (uint8_t)salt_len);
    nbw_bytes(&w, low_salt, salt_len);
    count_pos = w.pos;
    nbw_u8(&w, 0);

    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < g_nvars; i++) {
        size_t klen, need;
        if (!g_vars[i].used || _stricmp(g_vars[i].salt, low_salt) != 0) continue;
        klen = strlen(g_vars[i].key);
        need = 1u + klen + g_vars[i].val_len;
        if (pair_count > 0 && (w.pos + need > SH_NET_CUSTOM_MAX_PACKET || pair_count >= NET_MAX_SYNC_PAIRS)) {
            pkt[count_pos] = pair_count;
            ReleaseSRWLockShared(&g_net_lock);
            if (!net_send_custom_wire(pkt, w.pos, 0, peer_mask)) sent_any = 0;
            AcquireSRWLockShared(&g_net_lock);
            w.pos = count_pos + 1u;
            w.overflow = 0;
            pair_count = 0;
        }
        if (w.pos + need <= SH_NET_CUSTOM_MAX_PACKET && i < g_nvars && g_vars[i].used) {
            nbw_u8(&w, (uint8_t)klen);
            nbw_bytes(&w, g_vars[i].key, klen);
            nbw_bytes(&w, g_vars[i].val, g_vars[i].val_len);
            pair_count++;
        }
    }
    ReleaseSRWLockShared(&g_net_lock);

    if (pair_count > 0) {
        pkt[count_pos] = pair_count;
        if (!net_send_custom_wire(pkt, w.pos, 0, peer_mask)) sent_any = 0;
    }
    return sent_any;
}

static int net_is_client_now(void)
{
    if (sh_script_realm() == SH_API_REALM_CLIENT) return 1;
    if (g_ne && g_ne->is_host && !g_ne->is_host()) return 1;
    return 0;
}

/* ============================================================ Lua bindings */

static int l_net_realm(lua_State *L)
{
    lua_pushstring(L, net_is_client_now() ? "client" : "server");
    return 1;
}

static int l_net_is_client(lua_State *L)
{
    lua_pushboolean(L, net_is_client_now());
    return 1;
}

static int l_net_is_host(lua_State *L)
{
    lua_pushboolean(L, !net_is_client_now());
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
    uint16_t mask = 0;
    int is_local = 0;
    int peer = -2;
    if (!ent) { lua_pushnil(L); return 1; }
    if (sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER)
        sh_script_refuse(L, "\"net.player_peer\" requires a player handle");
    if (!g_ne || !g_ne->player_target || !g_ne->player_target(ent, &mask, &is_local, &peer)) {
        lua_pushnil(L);
        return 1;
    }
    if (is_local) {
        int lp = (g_ne && g_ne->local_peer) ? g_ne->local_peer() : -1;
        lua_pushinteger(L, (lua_Integer)lp);
        return 1;
    }
    if (peer < 0) {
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

static const char *check_channel_arg(lua_State *L, int idx, const char *call, const char *what)
{
    size_t len = 0;
    const char *s;
    if (lua_type(L, idx) != LUA_TSTRING)
        sh_script_refuse(L, "\"%s\" needs a %s string, got %s", call, what,
                         lua_isnoneornil(L, idx) ? "nothing" : luaL_typename(L, idx));
    s = lua_tolstring(L, idx, &len);
    if (!s || len == 0 || len > SH_NET_MAX_CHANNEL_LEN)
        sh_script_refuse(L, "\"%s\" %s must be 1..%u bytes", call, what, (unsigned)SH_NET_MAX_CHANNEL_LEN);
    return s;
}

static void net_ensure_recv_hook(void)
{
    if (g_ne && g_ne->ensure_recv_hook) (void)g_ne->ensure_recv_hook();
}

static int net_state_gc(lua_State *L)
{
    listener_remove_all_for_state(L);
    return 0;
}

static int net_hook_tostring(lua_State *L)
{
    net_hook_ud *u = (net_hook_ud *)luaL_testudata(L, 1, SHS_MT_NET_HOOK);
    int alive = 0, i;
    if (u && u->id) {
        AcquireSRWLockShared(&g_net_lock);
        for (i = 0; i < g_nlisteners; i++) {
            if (g_listeners[i].id == u->id) { alive = 1; break; }
        }
        ReleaseSRWLockShared(&g_net_lock);
    }
    if (alive) lua_pushfstring(L, "net_hook(%u)", (unsigned)u->id);
    else lua_pushstring(L, "net_hook (removed)");
    return 1;
}

static int l_net_hook_remove(lua_State *L)
{
    net_hook_ud *u = (net_hook_ud *)luaL_testudata(L, 1, SHS_MT_NET_HOOK);
    if (!u) sh_script_refuse(L, "\"remove\" is a call on a net_hook returned by net.on or net.on_var");
    if (u->id) {
        listener_remove_by_id(u->id, L);
        u->id = 0;
    }
    return 0;
}

static int l_net_send(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *channel;
    uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t pkt_len = 0;
    char err[160] = { 0 };
    int is_client = net_is_client_now();
    int to_host = 0, also_local = 0;
    uint16_t mask = 0;
    int ok = 1;

    if (is_client) {
        int t = lua_type(L, 1);
        if (t == LUA_TNONE || t == LUA_TNIL) {
            to_host = 1;
        } else if (t == LUA_TSTRING) {
            const char *s = lua_tostring(L, 1);
            if (!strcmp(s, "host") || !strcmp(s, "server")) to_host = 1;
            else if (!strcmp(s, "local")) also_local = 1;
            else sh_script_refuse(L, "\"net.send\" on a client sends to the host (pass nil or \"host\")");
        } else {
            sh_script_refuse(L, "\"net.send\" on a client sends to the host (pass nil or \"host\")");
        }
    } else {
        int t = lua_type(L, 1);
        if (t == LUA_TNONE || t == LUA_TNIL) {
            /* On host: nil targets all remote peers (consistent with M3 spec). */
            mask = 0xFFFFu;
            also_local = 0;
        } else if (!parse_target(L, 1, "net.send", &mask, &also_local)) {
            lua_pushboolean(L, 0);
            return 1;
        }
    }

    channel = check_channel_arg(L, 2, "net.send", "channel");
    if (!sh_net_custom_encode_lua(L, 3, SH_NET_SUBOP_MSG, salt, channel,
                                  pkt, sizeof pkt, &pkt_len, err, sizeof err)) {
        sh_script_refuse(L, "\"net.send\" %s", err[0] ? err : "could not encode payload");
    }

    net_ensure_recv_hook();

    if (to_host || mask != 0) {
        ok = net_send_custom_wire(pkt, pkt_len, to_host, mask);
        if (!ok) {
            lua_pushboolean(L, 0);
            return 1;
        }
    }
    if (also_local) {
        sh_net_custom_hdr hdr;
        int local_peer = (g_ne && g_ne->local_peer) ? g_ne->local_peer() : -1;
        if (sh_net_custom_parse_header(pkt, pkt_len, &hdr)) {
            dispatch_listeners(0, local_peer, hdr.salt, hdr.channel,
                               pkt + hdr.payload_off, pkt_len - hdr.payload_off);
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

static int l_net_on(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *channel = check_channel_arg(L, 1, "net.on", "channel");
    uint32_t id;
    net_hook_ud *u;
    if (lua_type(L, 2) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"net.on\" needs a handler function as its second value, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    net_ensure_recv_hook();
    id = listener_add(L, 0, salt, channel, 2);
    if (!id) return luaL_error(L, "not enough memory");
    u = (net_hook_ud *)lua_newuserdatauv(L, sizeof *u, 0);
    u->id = id;
    luaL_setmetatable(L, SHS_MT_NET_HOOK);
    return 1;
}

static int l_net_set_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key = check_channel_arg(L, 1, "net.set_var", "key");
    uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t pkt_len = 0;
    char err[160] = { 0 };
    sh_net_custom_hdr hdr;
    int mp;

    if (net_is_client_now()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!sh_net_custom_encode_lua(L, 2, SH_NET_SUBOP_VAR_SET, salt, key,
                                  pkt, sizeof pkt, &pkt_len, err, sizeof err)) {
        sh_script_refuse(L, "\"net.set_var\" %s", err[0] ? err : "could not encode value");
    }
    if (!sh_net_custom_parse_header(pkt, pkt_len, &hdr)) {
        lua_pushboolean(L, 0);
        return 1;
    }

    net_ensure_recv_hook();
    mp = (g_ne && g_ne->is_multiplayer && g_ne->is_multiplayer()) ? 1 : 0;
    if (mp) {
        if (!net_send_custom_wire(pkt, pkt_len, 0, 0xFFFFu)) {
            lua_pushboolean(L, 0);
            return 1;
        }
    }

    net_var_store_set(hdr.salt, hdr.channel, pkt + hdr.payload_off, pkt_len - hdr.payload_off);
    dispatch_listeners(1, -1, hdr.salt, hdr.channel, pkt + hdr.payload_off, pkt_len - hdr.payload_off);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_net_get_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key = check_channel_arg(L, 1, "net.get_var", "key");
    uint8_t val[SH_NET_CUSTOM_MAX_PACKET];
    size_t val_len = 0;
    net_buf_r r;

    net_ensure_recv_hook();
    if (!net_var_store_get(salt, key, val, sizeof val, &val_len)) {
        lua_pushnil(L);
        return 1;
    }
    r.buf = val;
    r.len = val_len;
    r.pos = 0;
    r.err = 0;
    if (!decode_lua_val(L, &r, 0) || r.err || r.pos != r.len) {
        lua_pushnil(L);
        return 1;
    }
    return 1;
}

static int l_net_on_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key = check_channel_arg(L, 1, "net.on_var", "key");
    uint32_t id;
    net_hook_ud *u;
    if (lua_type(L, 2) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"net.on_var\" needs a handler function as its second value, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    net_ensure_recv_hook();
    id = listener_add(L, 1, salt, key, 2);
    if (!id) return luaL_error(L, "not enough memory");
    u = (net_hook_ud *)lua_newuserdatauv(L, sizeof *u, 0);
    u->id = id;
    luaL_setmetatable(L, SHS_MT_NET_HOOK);
    return 1;
}

static void open_net(lua_State *L)
{
    luaL_newmetatable(L, SHS_MT_NET_HOOK);
    lua_newtable(L);
    sh_script_api_fill(L, SH_API_NS_NET_HOOK);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, net_hook_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_pushstring(L, SHS_MT_NET_HOOK);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);

    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_NET_CBS);

    luaL_newmetatable(L, SHS_MT_NET_GC);
    lua_pushcfunction(L, net_state_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    (void)lua_newuserdatauv(L, sizeof(int), 0);
    luaL_setmetatable(L, SHS_MT_NET_GC);
    lua_setfield(L, LUA_REGISTRYINDEX, SHS_REG_NET_GC);
}

#include "script_api_net.gen.h"

void sh_script_net_register(void)
{
    if (g_net_registered) return;
    g_net_registered = 1;
    sh_script_api_set_net_input_mods(sh_script_net_send_input_mods,
                                     sh_script_net_peer_input_mods,
                                     sh_script_net_player_peer,
                                     sh_script_net_ensure_recv);
    sh_script_api_add_rows(k_api_net, K_API_NET_COUNT);
    sh_script_api_add_opener(open_net);
    sh_script_api_add_closer(sh_script_net_reset);
    sh_script_api_add_ticker(sh_script_net_pump);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

/* Verified build 13954591 engine offsets (VK & GL identical). */
#define NET_SESSION_ACTING_LOBBY_VOFF 0x340u  /* idSession::GetActingGameStateLobby */
#define NET_LOBBY_HAS_ACTIVE_VOFF     0x028u  /* idLobby::HasActivePeers */
#define NET_LOBBY_IS_HOST_VOFF        0x008u  /* idLobby::IsHost */
#define NET_LOBBY_NUM_USERS_VOFF      0x030u  /* idLobby::GetNumLobbyUsers */
#define NET_LOBBY_PEERS_OFF           0xB728u /* peer_t* array */
#define NET_LOBBY_PEER_COUNT_OFF      0xB730u /* int peer count */
#define NET_LOBBY_PEER_STRIDE         0x4B8u  /* sizeof(peer_t); state==2 is connected */
#define NET_COMMON_RELIABLE_VOFF      0x3D8u  /* idCommonLocal::ProcessGameReliableMessage */
#define NET_PLAYER_IS_LOCAL_VOFF      0x7E8u  /* idPlayer::IsLocallyControlled */

typedef void     (*net_send_to_peers_fn)(void *lobby, int game_msg_id, const sh_net_bitmsg *msg,
                                         uint8_t also_local, uint16_t peer_mask);
typedef void     (*net_queue_reliable_fn)(void *lobby, int peer, uint8_t wire_type,
                                          const uint8_t *data, int len, uint8_t replace_existing);
typedef void     (*net_handle_reliable_fn)(void *lobby, int peer, sh_net_bitmsg *msg);
typedef uint16_t (*net_player_peer_mask_fn)(void *player);
typedef uint8_t  (*net_game_is_server_fn)(void *game);
typedef void    *(*net_acting_lobby_fn)(void *session);
typedef uint8_t  (*net_lobby_bool_fn)(void *lobby);
typedef int      (*net_lobby_int_fn)(void *lobby);
typedef void     (*net_common_reliable_fn)(void *common, int game_msg_id, const sh_net_bitmsg *msg, int peer);
typedef uint8_t  (*net_player_local_fn)(void *player);

static net_send_to_peers_fn    g_fn_send_to_peers;
static net_queue_reliable_fn   g_fn_queue_reliable;
static net_player_peer_mask_fn g_fn_player_peer_mask;
static net_game_is_server_fn   g_fn_game_is_server;
static void                   *g_target_handle_reliable;
static uint8_t                 g_handle_reliable_bytes[SH_NET_HANDLE_RELIABLE_STOLEN];
static net_handle_reliable_fn  g_orig_handle_reliable;
static int                     g_handle_reliable_hooked;
static int                     g_handle_reliable_failed;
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
    int peer = -2;
    if (!player) return 0;
    __try {
        void **vt = *(void ***)player;
        if (vt) is_local = ((net_player_local_fn)vt[NET_PLAYER_IS_LOCAL_VOFF / sizeof(void *)])(player) != 0 ? 1 : 0;
        if (!is_local && player == sh_entity_local_player()) is_local = 1;
        if (g_fn_player_peer_mask) mask = g_fn_player_peer_mask(player);
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    if (is_local) {
        peer = -1;
    } else if (mask != 0) {
        int b;
        for (b = 0; b < 16; b++) {
            if ((mask & (uint16_t)(1u << (unsigned)b)) != 0) { peer = b; break; }
        }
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

static int eng_peer_connected(void *lobby, int peer)
{
    int connected = 0;
    if (!lobby || peer < 0) return 0;
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *peers = *(const uint8_t *const *)(lb + NET_LOBBY_PEERS_OFF);
        int count = *(const int *)(lb + NET_LOBBY_PEER_COUNT_OFF);
        if (peers && peer < count && count <= 64) {
            const int *state = (const int *)(peers + (size_t)peer * NET_LOBBY_PEER_STRIDE);
            if (*state == 2) connected = 1;
        }
    } __except (av_only(GetExceptionCode())) {
        connected = 0;
    }
    return connected;
}

/* The sender of the HandleReliableMsg call running on this thread: idLobby::HandleReliableMsg (lobby, peerIndex,
 * msg) dispatches a reliable game message (wire > 0x32, so the lobby ready command 0xB6) synchronously through
 * idCommonLocal +0x3D8 with the same peer index, so a handler further down (SetLobbyUserReady) can ask who sent it. */
static __declspec(thread) void *t_sender_lobby;
static __declspec(thread) int   t_sender_peer = -1;

int sh_script_net_current_sender(void **lobby)
{
    if (lobby) *lobby = t_sender_lobby;
    return t_sender_lobby ? t_sender_peer : -1;
}

/* A custom frame of scope 0 (product control or client modifier sync): handled whether or not a script runs. */
static int msg_is_product(const sh_net_bitmsg *msg)
{
    const uint8_t *raw = msg->read_data + msg->read_count + 1;
    size_t rem = (size_t)(msg->cur_size - msg->read_count - 1);
    if (sh_net_product_body(raw, rem, NULL) != NULL) return 1;
    return rem == 6u && raw[0] == SH_NET_CUSTOM_MAGIC_0 && raw[1] == SH_NET_CUSTOM_MAGIC_1 &&
           raw[2] == SH_NET_CUSTOM_VERSION && raw[3] == SH_NET_SUBOP_INPUT_MODS && raw[4] == 0;
}

static void handle_reliable_detour(void *lobby, int peer, sh_net_bitmsg *msg)
{
    int consumed = 0;
    void *outer_lobby = t_sender_lobby;
    int outer_peer = t_sender_peer;
    if (lobby && msg) {
        __try {
            if (msg->read_data && msg->read_bit == 0 &&
                msg->read_count >= 0 && msg->read_count < msg->cur_size &&
                msg->read_data[msg->read_count] == SH_NET_WIRE_CUSTOM &&
                eng_peer_connected(lobby, peer) &&
                (msg_is_product(msg) || sh_script_active())) {
                t_sender_lobby = lobby;
                t_sender_peer = peer;
                consumed = sh_script_net_handle_reliable_msg(peer, msg);
            }
        } __except (av_only(GetExceptionCode())) {
            consumed = 0;
        }
    }
    if (!consumed && g_orig_handle_reliable) {
        t_sender_lobby = lobby;
        t_sender_peer = peer;
        __try {
            g_orig_handle_reliable(lobby, peer, msg);
        } __finally {
            t_sender_lobby = outer_lobby;
            t_sender_peer = outer_peer;
        }
    }
    t_sender_lobby = outer_lobby;
    t_sender_peer = outer_peer;
}

static int eng_ensure_recv_hook(void)
{
    int same = 0;
    void *tramp;
    if (g_handle_reliable_hooked) return 1;
    if (g_handle_reliable_failed || !g_target_handle_reliable) return 0;
    __try {
        same = !memcmp(g_target_handle_reliable, g_handle_reliable_bytes, SH_NET_HANDLE_RELIABLE_STOLEN);
    } __except (av_only(GetExceptionCode())) {
        same = 0;
    }
    if (!same) {
        g_handle_reliable_failed = 1;
        backend_log("SCRIPTS: idLobby::HandleReliableMsg prologue mismatch; custom 0x32 receive unavailable");
        return 0;
    }
    tramp = hook_prepare(g_target_handle_reliable, (void *)handle_reliable_detour, SH_NET_HANDLE_RELIABLE_STOLEN);
    if (!tramp) {
        char msg[192];
        g_handle_reliable_failed = 1;
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
                    "SCRIPTS: idLobby::HandleReliableMsg detour prepare failed (%s)", hook_last_failure());
        backend_log(msg);
        return 0;
    }
    g_orig_handle_reliable = (net_handle_reliable_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_orig_handle_reliable = NULL;
        g_handle_reliable_failed = 1;
        backend_log("SCRIPTS: idLobby::HandleReliableMsg detour commit failed");
        return 0;
    }
    g_handle_reliable_hooked = 1;
    {
        char msg[160];
        _snprintf_s(msg, sizeof msg, _TRUNCATE,
                    "SCRIPTS: co-op custom 0x32 reliable receive hook installed at %p", g_target_handle_reliable);
        backend_log(msg);
    }
    return 1;
}

/* The engine's counters QueueReliableMessage checks: peer record +0x240 (the reliable channel), its queued bytes
 * at +0x2268 and message count / capacity at +0x1F60 / +0x1F64. -1 when the peer is not connected. */
int sh_script_net_lobby_peer_unacked(void *lobby, int peer)
{
    int unacked = -1;
    if (!lobby || peer < 0) return -1;
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *peers = *(const uint8_t *const *)(lb + NET_LOBBY_PEERS_OFF);
        int count = *(const int *)(lb + NET_LOBBY_PEER_COUNT_OFF);
        if (peers && peer < count && count <= 64) {
            const uint8_t *record = peers + (size_t)peer * NET_LOBBY_PEER_STRIDE;
            const uint8_t *channel = *(const uint8_t *const *)(record + SH_NET_PEER_CHANNEL_OFF);
            if (*(const int *)record == 2 && channel) {
                int qbytes = *(const int *)(channel + SH_NET_CHANNEL_QUEUED_BYTES);
                int qcount = *(const int *)(channel + SH_NET_CHANNEL_QUEUED_COUNT);
                int qcap   = *(const int *)(channel + SH_NET_CHANNEL_QUEUE_CAP);
                unacked = sh_script_net_effective_unacked(qbytes, qcount, qcap);
            }
        }
    } __except (av_only(GetExceptionCode())) {
        unacked = -1;
    }
    return unacked;
}

static int eng_peer_unacked(int peer)
{
    return sh_script_net_lobby_peer_unacked(eng_acting_lobby(), peer);
}

/* The acting lobby's host peer index; -1 on the host itself (idLobby vtable +0x8, IsHost: HandleConnectionRequest
 * refuses "since not a host" on it). */
static int eng_host_peer(void)
{
    void *lobby = eng_acting_lobby();
    int host = -1;
    if (!lobby) return -1;
    __try {
        void **vt = *(void ***)lobby;
        if (!vt || ((net_lobby_bool_fn)vt[NET_LOBBY_IS_HOST_VOFF / sizeof(void *)])(lobby)) return -1;
        host = *(const int *)((const uint8_t *)lobby + SH_NET_LOBBY_HOST_PEER_OFF);
    } __except (av_only(GetExceptionCode())) {
        host = -1;
    }
    return host;
}

int sh_script_net_send_product(void *lobby, int peer, const uint8_t *body, size_t len)
{
    uint8_t pkt[5 + SH_NET_PRODUCT_MAX_BODY];
    size_t n = sh_net_product_frame(pkt, sizeof pkt, body, len);
    int unacked = sh_script_net_lobby_peer_unacked(lobby, peer);
    if (!n || !g_fn_queue_reliable || unacked < 0 || (uint32_t)unacked + n + 1u > SH_NET_UNACKED_LIMIT) return 0;
    __try {
        g_fn_queue_reliable(lobby, peer, SH_NET_WIRE_CUSTOM, pkt, (int)n, 0);
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    return 1;
}

static int eng_send_custom(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask)
{
    void *lobby;
    int sent = 0;
    if (!pkt || len == 0 || len > SH_NET_CUSTOM_MAX_PACKET || !g_fn_queue_reliable) return 0;
    lobby = eng_acting_lobby();
    if (!lobby) return 0;

    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *peers = *(const uint8_t *const *)(lb + NET_LOBBY_PEERS_OFF);
        int count = *(const int *)(lb + NET_LOBBY_PEER_COUNT_OFF);
        if (!peers || count <= 0 || count > 64) return 0;

        if (to_host) {
            int host_peer = *(const int *)(lb + SH_NET_LOBBY_HOST_PEER_OFF);
            if (host_peer >= 0 && host_peer < count) {
                const int *state = (const int *)(peers + (size_t)host_peer * NET_LOBBY_PEER_STRIDE);
                if (*state == 2) {
                    g_fn_queue_reliable(lobby, host_peer, SH_NET_WIRE_CUSTOM, pkt, (int)len, 0);
                    sent = 1;
                }
            }
        } else {
            int limit = count < SH_NET_MAX_PEERS ? count : SH_NET_MAX_PEERS;
            int p;
            for (p = 0; p < limit; p++) {
                const int *state;
                if ((peer_mask & (uint16_t)(1u << (unsigned)p)) == 0) continue;
                state = (const int *)(peers + (size_t)p * NET_LOBBY_PEER_STRIDE);
                if (*state == 2) {
                    g_fn_queue_reliable(lobby, p, SH_NET_WIRE_CUSTOM, pkt, (int)len, 0);
                    sent++;
                }
            }
            if (sent == 0 && peer_mask == 0xFFFFu) sent = 1;
        }
    } __except (av_only(GetExceptionCode())) {
        sent = 0;
    }
    return sent > 0 ? 1 : 0;
}

static const sh_script_net_engine k_net_engine = {
    eng_is_host,
    eng_is_multiplayer,
    eng_peer_count,
    eng_local_peer,
    eng_player_target,
    eng_send_reliable,
    NULL,
    eng_send_custom,
    eng_ensure_recv_hook,
    eng_host_peer,
    eng_peer_unacked
};

static void **decode_rip_slot(const uint8_t *site)
{
    int32_t disp = 0;
    if (!site || site[0] != 0x48 || site[1] != 0x8B || site[2] != 0x0D) return NULL;
    memcpy(&disp, site + 3, 4);
    return (void **)(site + 7 + (intptr_t)disp);
}

typedef void (*start_voice_capture_fn)(void *);
static start_voice_capture_fn g_start_voice_capture;

static void start_voice_capture_if_needed(void *voice)
{
    /* GetRecipientsForTalker needs two distinct rows in the native talker list:
     * one local source and one remote destination. The frame loop retries while
     * talk is held, including when another player joins. */
    int talkers = *(const int *)((const uint8_t *)voice + 0x10);
    if (talkers != 0 && talkers != 1)
        g_start_voice_capture(voice);
}

static void install_voice_capture_guard(const uint8_t *module_base)
{
    sig_result r;
    void *tramp;
    if (g_start_voice_capture ||
        sig_resolve_one(module_base, &SH_NET_SIGNATURES[SH_NET_SIG_START_VOICE_CAPTURE], &r) != SIG_OK)
        return;
    tramp = hook_prepare_rip_load((void *)r.addr, (void *)start_voice_capture_if_needed, 16, 9);
    if (!tramp) return;
    g_start_voice_capture = (start_voice_capture_fn)tramp;
    if (hook_commit(tramp) != B2_PATCH_OK) {
        if (hook_unpatch(tramp)) g_start_voice_capture = NULL;
        backend_log("NETWORK: voice capture guard unavailable");
    } else {
        backend_log("NETWORK: skipping Steam voice capture in solo sessions");
    }
}

/* The reliable queue and the HandleReliableMsg target; 1 when both are known. Idempotent: once the detour is in,
 * the prologue no longer matches its signature and the recorded bytes are kept. */
static int net_resolve_lobby_transport(const uint8_t *module_base)
{
    sig_result r;
    if (!g_fn_queue_reliable &&
        sig_resolve_one(module_base, &SH_NET_SIGNATURES[SH_NET_SIG_LOBBY_QUEUE_RELIABLE], &r) == SIG_OK)
        g_fn_queue_reliable = (net_queue_reliable_fn)r.addr;
    if (!g_target_handle_reliable &&
        sig_resolve_one(module_base, &SH_NET_SIGNATURES[SH_NET_SIG_LOBBY_HANDLE_RELIABLE], &r) == SIG_OK) {
        g_target_handle_reliable = (void *)r.addr;
        memcpy(g_handle_reliable_bytes, (const void *)r.addr, SH_NET_HANDLE_RELIABLE_STOLEN);
    }
    return g_fn_queue_reliable && g_target_handle_reliable;
}

int sh_script_net_bind_lobby_transport(const uint8_t *module_base)
{
    if (!module_base || !net_resolve_lobby_transport(module_base)) return 0;
    return eng_ensure_recv_hook();
}

int sh_script_net_install(const uint8_t *module_base)
{
    sig_result r;
    int ok = 0;
    int custom_ok = 0;
    if (!module_base) return 0;

    install_voice_capture_guard(module_base);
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
    if (net_resolve_lobby_transport(module_base)) custom_ok = 2;
    if (!g_common_slot) {
        g_common_slot = (void **)glb_resolve(module_base, "validator_manager", NULL);
    }
    if (!g_game_slot) {
        g_game_slot = (void **)glb_resolve(module_base, "game_manager_slot", NULL);
    }

    sh_script_net_set_engine(&k_net_engine);
    sh_script_net_register();
    if (ok >= 3 && g_session_slot && g_game_slot && g_common_slot) {
        backend_log(custom_ok >= 2
            ? "SCRIPTS: co-op reliable transport resolved (stock 0x18/0x7D-0x85 + custom 0x32 recv)"
            : "SCRIPTS: host co-op reliable presentation transport (0x18, 0x7D-0x85) resolved");
        return 1;
    }
    backend_log("SCRIPTS: host co-op transport partially resolved; solo-only fallback active");
    return 0;
}

#endif /* SH_SCRIPT_PURE */
