/* script_api_net.c -- Co-op presentation messages (Phase 2 Lane M1), client
 * presentation realm inspection (Phase 6 Lane M2), and mod-scoped custom
 * messaging & replicated variables over vanilla-safe wire byte 0x32 (Phase 6
 * Lane M3), held back while a peer's reliable queue is full and capped on
 * receipt; scope 0 of 0x32 carries the product's own lobby control frames.
 * Typed, directed channels (net.on opts), entity net vars, the late joiner's
 * state (pushed on join and requested when client scripts start) and the session's people.
 *
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_net.h"
#include "../../script_api_common.h"
#include "../../script_internal.h"   /* SHS_MT_ENTITY: an entity value in a payload */

#include "../../../player_skin.h"
#include "../../../player_hud.h"
#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#include "../../../engine_globals.h"
#include "../../../entity.h"
#include "../../../hook.h"
#include "../../script_store.h"
#include "../weapon/script_api_weapon.h"
#include "../player/script_api_camera.h"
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

/* What a listener hears: a channel (net.on), a map variable (net.on_var) or an entity's net var (on.net_var). */
#define NET_LISTEN_MSG  0
#define NET_LISTEN_VAR  1
#define NET_LISTEN_ENT  2

/* net.on opts.from */
#define NET_FROM_ANY    0
#define NET_FROM_HOST   1
#define NET_FROM_CLIENT 2

/* net.on opts.args types; NET_ARG_OPTIONAL marks one that also takes nil ("entity?"). */
enum {
    NET_ARG_ANY = 1, NET_ARG_NIL, NET_ARG_BOOLEAN, NET_ARG_NUMBER, NET_ARG_INTEGER, NET_ARG_STRING, NET_ARG_VEC3,
    NET_ARG_TABLE, NET_ARG_ENTITY, NET_ARG_PLAYER
};
#define NET_ARG_OPTIONAL 0x80u
static const char *const k_net_arg_names[] = {
    "", "any", "nil", "boolean", "number", "integer", "string", "vec3", "table", "entity", "player"
};

typedef struct net_listener {
    uint32_t   id;
    int        kind;                              /* NET_LISTEN_* */
    char       salt[SH_NET_MAX_SALT_LEN + 1];
    char       key[SH_NET_MAX_CHANNEL_LEN + 1];
    uint32_t   net_id;                            /* NET_LISTEN_ENT: the entity's net id */
    int        from;                              /* NET_FROM_* */
    int        nargs;                             /* -1: untyped */
    uint8_t    args[SH_NET_MAX_ARGS];
    uint64_t   warn_ms;                           /* the last drop line, and the drops since */
    uint32_t   dropped;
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

/* One entity net var: (mod, net id, key) -> encoded value. `full` is the spawn id the host set it on, which the host
 * checks to clear the entry when the entity leaves (0 on a client, which clears on the host's ENT_CLEAR). */
typedef struct net_ent_var {
    int      used;
    char     salt[SH_NET_MAX_SALT_LEN + 1];
    uint32_t id;
    uint32_t full;
    char     key[SH_NET_MAX_CHANNEL_LEN + 1];
    uint8_t *val;
    size_t   val_len;
} net_ent_var;

typedef struct net_rx_pkt {
    int     sender_peer;   /* physical connection until delivery, including the host */
    int     from_host;
    size_t  len;
    uint8_t data[SH_NET_CUSTOM_MAX_PACKET];
} net_rx_pkt;

/* A person of the session and the presence generation they were last seen in. */
typedef struct net_person {
    uint64_t key;
    uint32_t gen;
    int      present;
} net_person;

/* The late joiner's state owed to one peer for one mod: map variables (phase 0), then entity net vars (phase 1);
 * done (phase 2) is kept for NET_SYNC_REPEAT_MS so a repeated request is not answered again. */
#define NET_SYNC_WANTS      32
#define NET_SYNC_JOBS       (NET_SYNC_WANTS * SH_NET_MAX_PEERS)
#define NET_SYNC_REPEAT_MS  10000u
typedef struct net_sync_job {
    int      used;
    int      peer;
    char     salt[SH_NET_MAX_SALT_LEN + 1];
    int      phase;
    int      cursor;
    uint64_t done_ms;
} net_sync_job;

/* Active mod salts for host join snapshots and client readiness requests. */
typedef struct net_sync_want {
    char salt[SH_NET_MAX_SALT_LEN + 1];
    int  sent;
} net_sync_want;

static const sh_script_net_engine *g_ne;
static int             g_net_registered;
static SRWLOCK         g_net_lock = SRWLOCK_INIT;

/* Sends held per target (the peers, then the host) while its reliable queue is full. */
static net_tx_queue    g_tx[NET_TX_TARGETS];
static uint32_t        g_batch_packets = 0;
static uint32_t        g_batch_coalesced_frames = 0;
/* Received 0x32 bytes per sending peer in the current window. */
static net_rate_bucket g_rx_rate[SH_NET_MAX_PEERS];
static sh_net_product_fn g_product_fn;
static sh_net_hud_fn g_hud_fn;
void sh_script_net_set_hud_receiver(sh_net_hud_fn fn) { g_hud_fn = fn; }
static sh_net_skin_fn g_skin_fn;
void sh_script_net_set_skin_receiver(sh_net_skin_fn fn) { g_skin_fn = fn; }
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

/* Entity net vars, every mod's. */
static net_ent_var    *g_evars = NULL;
static int             g_nevars = 0;
static int             g_cevars = 0;
static int             g_evar_count = 0;
static uint64_t        g_evar_check_ms = 0;

/* The session's people, and the next presence generation. */
static net_person      g_people[2 * SH_NET_MAX_USERS];
static int             g_npeople = 0;
static uint32_t        g_person_gen = 1;
static uint64_t        g_people_ms = 0;

/* A congested peer can take several ticks to accept its initial snapshot. */
static struct { uint32_t spawn; int peer; } g_join[SH_NET_MAX_PLAYERS];
static net_sync_job    g_sync_jobs[NET_SYNC_JOBS];
static net_sync_want   g_sync_wants[NET_SYNC_WANTS];
static int             g_nsync_wants = 0;

static __declspec(thread) int t_net_dispatch_depth = 0;

/* The other machines in the session (the engine's peer count less this one), for the runtime's co-op checks. */
static int net_remote_peers(void)
{
    int n = (g_ne && g_ne->peer_count) ? g_ne->peer_count() - 1 : 0;
    return n > 0 ? n : 0;
}

void sh_script_net_set_engine(const sh_script_net_engine *engine)
{
    g_ne = engine;
    sh_script_set_remote_peers(engine ? net_remote_peers : NULL);
}

static void tx_clear_locked(int target)
{
    net_tx_node *node = g_tx[target].head;
    while (node) {
        net_tx_node *next = node->next;
        free(node);
        node = next;
    }
    memset(&g_tx[target], 0, sizeof g_tx[target]);
}

void sh_script_net_reset(void)
{
    AcquireSRWLockExclusive(&g_net_lock);
    for (int i = 0; i < g_nevars; i++) free(g_evars[i].val);
    free(g_evars);
    g_evars = NULL;
    g_nevars = g_cevars = g_evar_count = 0;
    g_evar_check_ms = 0;
    memset(g_people, 0, sizeof g_people);
    g_npeople = 0;
    g_people_ms = 0;
    memset(g_join, 0, sizeof g_join);
    memset(g_sync_jobs, 0, sizeof g_sync_jobs);
    memset(g_sync_wants, 0, sizeof g_sync_wants);
    g_nsync_wants = 0;
    for (int t = 0; t < NET_TX_TARGETS; t++) tx_clear_locked(t);
    g_batch_packets = 0;
    g_batch_coalesced_frames = 0;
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
    uint32_t low24 = spawn_id & SH_NET_ID_MASK;
    if (out_len) *out_len = 0;
    if (!buf || cap < 3u || !SH_NET_IS_NETWORKED(spawn_id))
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
    return msg_id == SH_NET_MSG_PLAY_AI_SOUND || msg_id == SH_NET_MSG_HIDE_SHOW ||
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

/* Batch only adjacent data messages. Stock sends keep their wire type and
 * order. Leave one large or solitary frame in its original representation. */
static void tx_drain_locked(void)
{
    if (!g_ne || !g_ne->peer_unacked) return;
    for (int t = 0; t < NET_TX_TARGETS; t++) {
        while (g_tx[t].head) {
            net_tx_node *first = g_tx[t].head, *stop = first->next;
            int unacked = tx_unacked(t);
            if (unacked < 0) { tx_clear_locked(t); break; }
            uint32_t room = (uint32_t)unacked < SH_NET_UNACKED_LIMIT ?
                            SH_NET_UNACKED_LIMIT - (uint32_t)unacked - 1u : 0;
            if (first->len > room) break;
            const uint8_t *data = first->data;
            uint32_t len = first->len;
            uint32_t coalesced_frames = 0;
            uint8_t batch[SH_NET_CUSTOM_MAX_PACKET] = {
                SH_NET_CUSTOM_MAGIC_0, SH_NET_CUSTOM_MAGIC_1, SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_BATCH, 0
            };
            if (g_ne->batch_custom && !first->stock && stop && !stop->stock) {
                uint32_t pos = 5, packed = 0;
                for (net_tx_node *n = first; n && !n->stock; n = n->next) {
                    if (pos + 2 + n->len > sizeof batch || pos + 2 + n->len > room) break;
                    batch[pos++] = (uint8_t)n->len;
                    batch[pos++] = (uint8_t)(n->len >> 8);
                    memcpy(batch + pos, n->data, n->len);
                    pos += n->len;
                    packed++;
                    if (n != first) { data = batch; len = pos; stop = n->next; coalesced_frames = packed; }
                }
            }
            if (!tx_wire(first->stock, first->msg_id, data, len, 0, t == NET_TX_HOST,
                         t == NET_TX_HOST ? 0 : (uint16_t)(1u << (unsigned)t))) break;
            if (data == batch) {
                g_batch_packets++;
                g_batch_coalesced_frames += coalesced_frames;
            }
            while (g_tx[t].head != stop) {
                net_tx_node *n = g_tx[t].head;
                g_tx[t].head = n->next;
                g_tx[t].bytes -= n->len;
                free(n);
            }
            if (!stop) g_tx[t].tail = NULL;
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

static uint32_t tx_count_frames_locked(int target)
{
    uint32_t count = 0;
    const net_tx_node *n;
    if (target < 0 || target >= NET_TX_TARGETS) return 0;
    for (n = g_tx[target].head; n != NULL; n = n->next) count++;
    return count;
}

void sh_script_net_get_wire_stats(sh_net_wire_stats *out)
{
    int i, p;
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->tx_queue_cap       = SH_NET_TX_QUEUE_BYTES;
    out->unacked_throttle   = SH_NET_UNACKED_LIMIT;
    out->unacked_drop_cliff = SH_NET_ENGINE_MAX_MSG;
    out->rx_budget_cap      = SH_NET_RX_BUDGET_BYTES;
    out->max_global_vars    = SH_NET_MAX_GLOBAL_VARS;
    out->max_entity_vars    = SH_NET_MAX_ENT_VARS;

    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < g_nvars; i++) {
        if (g_vars[i].used) out->active_global_vars++;
    }
    for (i = 0; i < g_nevars; i++) {
        if (g_evars[i].used) out->active_entity_vars++;
    }
    if (g_nlisteners > 0) out->active_listeners = (uint32_t)g_nlisteners;
    if (g_rx_count > 0) out->rx_queue_frames = (uint32_t)g_rx_count;
    out->batch_packets          = g_batch_packets;
    out->batch_coalesced_frames = g_batch_coalesced_frames;
    out->host_tx_queue_bytes    = g_tx[NET_TX_HOST].bytes;
    out->host_tx_queue_frames   = tx_count_frames_locked(NET_TX_HOST);
    out->host_unacked_bytes     = tx_unacked(NET_TX_HOST);

    for (p = 0; p < SH_NET_MAX_PEERS; p++) {
        int unacked = tx_unacked(p);
        int sync_pend = 0;
        for (i = 0; i < NET_SYNC_JOBS; i++) {
            if (g_sync_jobs[i].used && g_sync_jobs[i].peer == p && g_sync_jobs[i].phase < 2) {
                sync_pend = 1;
                break;
            }
        }
        out->peers[p].peer            = p;
        out->peers[p].unacked_bytes   = unacked;
        out->peers[p].tx_queue_bytes  = g_tx[p].bytes;
        out->peers[p].tx_queue_frames = tx_count_frames_locked(p);
        out->peers[p].rx_window_bytes = g_rx_rate[p].bytes;
        out->peers[p].sync_pending    = sync_pend;
        out->peers[p].connected       = (unacked >= 0 || g_tx[p].bytes > 0 || sync_pend) ? 1 : 0;
        if (out->peers[p].connected) out->connected_peers++;
    }
    ReleaseSRWLockShared(&g_net_lock);
}

int sh_script_net_effective_unacked(int queued_bytes, int queued_count, int queue_cap)
{
    if (queued_bytes < 0) queued_bytes = 0;
    if (queued_count >= SH_NET_PACKET_LIMIT || (queue_cap > 0 && queued_count >= queue_cap / 2))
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
    if (!stock && g_ne->batch_custom) {
        if (to_host) {
            ok = tx_unacked(NET_TX_HOST) >= 0 && tx_hold(NET_TX_HOST, 0, 0, data, (uint32_t)len);
        } else {
            for (int p = 0; p < SH_NET_MAX_PEERS; p++)
                if ((mask & (1u << p)) && tx_unacked(p) >= 0 && !tx_hold(p, 0, 0, data, (uint32_t)len)) ok = 0;
        }
        ReleaseSRWLockExclusive(&g_net_lock);
        return ok;
    }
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
    /* Deliver to the host through the local control stack. The stock
     * message is for remote clients and does not own local teardown. */
    int direct = also_local && g_ne && g_ne->local_camera;
    if (!net_send_verified(activate ? SH_NET_MSG_ACTIVATE_CAMERA : SH_NET_MSG_DEACTIVATE_CAMERA,
                           buf, len, also_local && !direct, peer_mask)) return 0;
    return !direct || g_ne->local_camera(spawn_id, activate);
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
    if (t == LUA_TUSERDATA && sh_script_net_is_peer(L, idx, NULL)) {
        /* A person: the host's people are this machine (the host sends), a client's their peer. */
        sh_net_user u;
        if (!sh_script_net_check_peer(L, idx, call, &u)) return 0;
        if (u.peer < 0) {
            *out_local = 1;
            return 1;
        }
        if (u.peer >= SH_NET_MAX_PEERS) return 0;
        *out_mask = (uint16_t)(1u << (unsigned)u.peer);
        return 1;
    }
    {
        void *ent = sh_script_api_entity(L, idx, call, NULL);
        uint16_t mask = 0;
        int is_local = 0;
        if (!ent) return 0;
        if (sh_script_api_kind(ent) != SH_SCRIPT_KIND_PLAYER)
            sh_script_refuse(L, "\"%s\" target must be a player, a peer, a peer index, \"all\", \"remote\", \"local\", or nil", call);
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

/* The entity a net id names on this machine, or NULL: the id read back as the engine reads a networked spawn id. */
static void *net_entity_of(uint32_t id)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!e || !e->resolve || !sh_net_valid_id(id)) return NULL;
    return e->resolve(id | SH_NET_ID_NETWORKED);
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
    case LUA_TUSERDATA:
        if (luaL_testudata(L, idx, SHS_MT_ENTITY)) {
            /* An entity travels as its net id; one that is gone travels as nil, as it would arrive. */
            const sh_script_engine *e = sh_script_api_engine();
            void *ent = sh_script_api_entity(L, idx, "net", NULL);
            uint32_t sid = (ent && e && e->spawn_id) ? e->spawn_id(ent) : SH_SCRIPT_SPAWN_ID_NONE, id;
            if (sid == SH_SCRIPT_SPAWN_ID_NONE) {
                if (!nbw_u8(w, SH_NET_TAG_NIL)) goto overflow;
                return 1;
            }
            if (!SH_NET_IS_NETWORKED(sid)) {
                net_err(err, err_cap, "payload holds an entity that exists on this machine only (it is not networked)");
                return 0;
            }
            id = sid & SH_NET_ID_MASK;
            if (!nbw_u8(w, SH_NET_TAG_ENTITY) || !nbw_bytes(w, &id, sizeof id)) goto overflow;
            return 1;
        }
        /* fall through: any other object cannot travel */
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
    case SH_NET_TAG_ENTITY: {
        uint32_t id = 0;
        if (!nbr_bytes(r, &id, sizeof id) || !sh_net_valid_id(id)) { r->err = 1; return 0; }
        return 1;
    }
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
    case SH_NET_TAG_ENTITY: {
        uint32_t id = 0;
        if (!nbr_bytes(r, &id, sizeof id) || !sh_net_valid_id(id)) { r->err = 1; return 0; }
        sh_script_api_push_engine_entity(L, net_entity_of(id));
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
    if (subop < SH_NET_SUBOP_MSG || subop > SH_NET_SUBOP_SYNC_REQ) return 0;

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

    switch (subop) {
    case SH_NET_SUBOP_MSG:
    case SH_NET_SUBOP_VAR_SET:
    case SH_NET_SUBOP_CALL:
    case SH_NET_SUBOP_ENT_SET:
        if (!nbr_u8(&r, &chan_len) || chan_len == 0 || chan_len > SH_NET_MAX_CHANNEL_LEN) return 0;
        if (r.pos + chan_len >= r.len) return 0; /* must have >= 1 byte typed payload */
        if (out) {
            memcpy(out->channel, r.buf + r.pos, chan_len);
            out->channel[chan_len] = '\0';
        }
        r.pos += chan_len;
        break;
    case SH_NET_SUBOP_VAR_SYNC:
    case SH_NET_SUBOP_ENT_SYNC:
        if (r.pos >= r.len) return 0; /* must have pair_count byte */
        break;
    case SH_NET_SUBOP_ENT_CLEAR:
        if (r.len - r.pos != 4u) return 0; /* the net id */
        break;
    default: /* SH_NET_SUBOP_SYNC_REQ */
        if (r.pos != r.len) return 0;
        break;
    }
    if (out) out->payload_off = r.pos;
    return 1;
}

/* One mod frame: the header (magic, version, subop, salt, then the channel or key), then for CALL the value count,
 * for ENT_SET the entity's net id, then `count` values from stack index `first` (none is one nil for MSG, VAR_SET
 * and ENT_SET). */
static int net_encode_frame(lua_State *L, int first, int count, uint8_t subop, const char *salt, const char *channel,
                            uint32_t net_id, uint8_t *out_buf, size_t out_cap, size_t *out_len,
                            char *err_out, size_t err_cap)
{
    net_buf_w w;
    size_t salt_len, chan_len, i;
    char low_salt[SH_NET_MAX_SALT_LEN + 1];
    if (out_len) *out_len = 0;
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!L || !out_buf || !salt || !channel) { net_err(err_out, err_cap, "invalid arguments"); return 0; }
    if (subop != SH_NET_SUBOP_MSG && subop != SH_NET_SUBOP_VAR_SET && subop != SH_NET_SUBOP_CALL &&
        subop != SH_NET_SUBOP_ENT_SET) { net_err(err_out, err_cap, "invalid sub-opcode"); return 0; }
    if (count < 0 || count > SH_NET_MAX_ARGS || (subop != SH_NET_SUBOP_CALL && count > 1)) {
        net_err(err_out, err_cap, "carries more than 16 values");
        return 0;
    }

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
        !nbw_bytes(&w, channel, chan_len) ||
        (subop == SH_NET_SUBOP_CALL && !nbw_u8(&w, (uint8_t)count)) ||
        (subop == SH_NET_SUBOP_ENT_SET && !nbw_bytes(&w, &net_id, sizeof net_id))) {
        net_err(err_out, err_cap, "packet header exceeds buffer capacity");
        return 0;
    }
    if (count == 0 && subop != SH_NET_SUBOP_CALL) {
        if (!nbw_u8(&w, SH_NET_TAG_NIL)) { net_err(err_out, err_cap, "packet header exceeds buffer capacity"); return 0; }
    }
    for (int k = 0; k < count; k++)
        if (!encode_lua_val(L, first + k, &w, 0, err_out, err_cap)) return 0;
    if (w.overflow || w.pos > SH_NET_CUSTOM_MAX_PACKET) {
        net_err(err_out, err_cap, "payload exceeds maximum 1024-byte packet size");
        return 0;
    }
    if (out_len) *out_len = w.pos;
    return 1;
}

int sh_net_custom_encode_lua(lua_State *L, int val_idx, uint8_t subop,
                             const char *salt, const char *channel,
                             uint8_t *out_buf, size_t out_cap, size_t *out_len,
                             char *err_out, size_t err_cap)
{
    if (L) val_idx = lua_absindex(L, val_idx);
    if (subop != SH_NET_SUBOP_MSG && subop != SH_NET_SUBOP_VAR_SET) {
        if (out_len) *out_len = 0;
        net_err(err_out, err_cap, "invalid sub-opcode");
        return 0;
    }
    return net_encode_frame(L, val_idx, 1, subop, salt, channel, 0, out_buf, out_cap, out_len, err_out, err_cap);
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

static int  net_is_client_now(void);
static int  net_send_custom_wire(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask);
static void net_ensure_recv_hook(void);

#define NET_EVAR_CHECK_MS     200u
#define NET_PEOPLE_REFRESH_MS 250u
#define NET_PEOPLE_CAP        (2 * SH_NET_MAX_USERS)
#define NET_DROP_LINE_MS      1000u

/* The first bytes of every mod frame: magic, version, sub-opcode and the salt (lower case). 0 when the salt is not
 * 1..16 bytes; `out` holds at least 5 + SH_NET_MAX_SALT_LEN bytes. */
static size_t net_head(uint8_t *out, uint8_t subop, const char *salt)
{
    size_t n = salt ? strlen(salt) : 0, i;
    if (n == 0 || n > SH_NET_MAX_SALT_LEN) return 0;
    out[0] = SH_NET_CUSTOM_MAGIC_0;
    out[1] = SH_NET_CUSTOM_MAGIC_1;
    out[2] = SH_NET_CUSTOM_VERSION;
    out[3] = subop;
    out[4] = (uint8_t)n;
    for (i = 0; i < n; i++) {
        char c = salt[i];
        out[5 + i] = (uint8_t)((c >= 'A' && c <= 'Z') ? c + 32 : c);
    }
    return 5 + n;
}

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

/* ---- entity net vars ----------------------------------------------------------------------------------------- */

static int evar_find_locked(const char *salt, uint32_t id, const char *key)
{
    int i;
    for (i = 0; i < g_nevars; i++)
        if (g_evars[i].used && g_evars[i].id == id && !strcmp(g_evars[i].key, key) && !_stricmp(g_evars[i].salt, salt))
            return i;
    return -1;
}

/* 1 when (salt, id, key) can take a value: it holds one already, or the store has room. */
static int evar_room(const char *salt, uint32_t id, const char *key)
{
    int ok;
    AcquireSRWLockShared(&g_net_lock);
    ok = g_evar_count < SH_NET_MAX_ENT_VARS || evar_find_locked(salt, id, key) >= 0;
    ReleaseSRWLockShared(&g_net_lock);
    return ok;
}

/* Sets one entity net var; a nil value clears it. `full` is the spawn id on the host, 0 on a client. 0 when the store
 * holds SH_NET_MAX_ENT_VARS already or memory ran out. */
static int evar_set(const char *salt, uint32_t id, uint32_t full, const char *key, const uint8_t *val, size_t len)
{
    int clear = !val || len == 0 || (len == 1u && val[0] == SH_NET_TAG_NIL);
    uint8_t *copy = NULL;
    int i, slot = -1, ok = 1;
    if (!salt || !salt[0] || !key || !key[0] || len > SH_NET_CUSTOM_MAX_PACKET) return 0;
    if (!clear) {
        copy = (uint8_t *)malloc(len);
        if (!copy) return 0;
        memcpy(copy, val, len);
    }
    AcquireSRWLockExclusive(&g_net_lock);
    i = evar_find_locked(salt, id, key);
    if (i >= 0) {
        free(g_evars[i].val);
        if (clear) {
            memset(&g_evars[i], 0, sizeof g_evars[i]);
            g_evar_count--;
        } else {
            g_evars[i].val = copy;
            g_evars[i].val_len = len;
            if (full) g_evars[i].full = full;
            copy = NULL;
        }
    } else if (!clear) {
        if (g_evar_count >= SH_NET_MAX_ENT_VARS) {
            ok = 0;
        } else {
            for (i = 0; i < g_nevars; i++) if (!g_evars[i].used) { slot = i; break; }
            if (slot < 0) {
                if (g_nevars == g_cevars) {
                    int cap = g_cevars ? g_cevars * 2 : 64;
                    net_ent_var *grown;
                    if (cap > SH_NET_MAX_ENT_VARS) cap = SH_NET_MAX_ENT_VARS;
                    grown = (net_ent_var *)realloc(g_evars, (size_t)cap * sizeof *grown);
                    if (grown) { g_evars = grown; g_cevars = cap; } else ok = 0;
                }
                if (ok) slot = g_nevars++;
            }
            if (ok) {
                net_ent_var *v = &g_evars[slot];
                memset(v, 0, sizeof *v);
                v->used = 1;
                _snprintf_s(v->salt, sizeof v->salt, _TRUNCATE, "%s", salt);
                _snprintf_s(v->key, sizeof v->key, _TRUNCATE, "%s", key);
                v->id = id;
                v->full = full;
                v->val = copy;
                v->val_len = len;
                copy = NULL;
                g_evar_count++;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_net_lock);
    free(copy);
    return ok;
}

static int evar_get(const char *salt, uint32_t id, const char *key, uint8_t *out, size_t cap, size_t *out_len)
{
    int i, found = 0;
    *out_len = 0;
    AcquireSRWLockShared(&g_net_lock);
    i = evar_find_locked(salt, id, key);
    if (i >= 0 && g_evars[i].val_len <= cap) {
        memcpy(out, g_evars[i].val, g_evars[i].val_len);
        *out_len = g_evars[i].val_len;
        found = 1;
    }
    ReleaseSRWLockShared(&g_net_lock);
    return found;
}

/* Every net var of entity `id` for mod `salt`. */
static void evar_drop(const char *salt, uint32_t id)
{
    int i;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nevars; i++) {
        if (g_evars[i].used && g_evars[i].id == id && !_stricmp(g_evars[i].salt, salt)) {
            free(g_evars[i].val);
            memset(&g_evars[i], 0, sizeof g_evars[i]);
            g_evar_count--;
        }
    }
    ReleaseSRWLockExclusive(&g_net_lock);
}

/* The host: the net vars of entities that left the map go, and the peers are told (one ENT_CLEAR per mod and
 * entity). Run by the pump at most every NET_EVAR_CHECK_MS; only the owner thread changes the host's entries. */
typedef struct net_clear_item { char salt[SH_NET_MAX_SALT_LEN + 1]; uint32_t id; } net_clear_item;

static void evar_check_removed(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint64_t now = net_now_ms();
    uint32_t *fulls = NULL;
    uint8_t *gone = NULL;
    net_clear_item *clears = NULL;
    int n, i, k, nclear = 0, mp;
    if (!e || !e->resolve || net_is_client_now()) return;
    if (g_evar_check_ms && now >= g_evar_check_ms && now - g_evar_check_ms < NET_EVAR_CHECK_MS) return;
    g_evar_check_ms = now ? now : 1;
    AcquireSRWLockShared(&g_net_lock);
    n = g_evar_count ? g_nevars : 0;
    ReleaseSRWLockShared(&g_net_lock);
    if (n <= 0) return;
    fulls = (uint32_t *)calloc((size_t)n, sizeof *fulls);
    gone = (uint8_t *)calloc((size_t)n, 1);
    clears = (net_clear_item *)calloc((size_t)n, sizeof *clears);
    if (!fulls || !gone || !clears) goto done;
    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < n && i < g_nevars; i++) fulls[i] = g_evars[i].used ? g_evars[i].full : 0;
    ReleaseSRWLockShared(&g_net_lock);
    for (i = 0; i < n; i++) {
        if (!fulls[i]) continue;
        for (k = 0; k < i && fulls[k] != fulls[i]; k++) {}
        gone[i] = (uint8_t)(k < i ? gone[k] : (e->resolve(fulls[i]) == NULL));
    }
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < n && i < g_nevars; i++) {
        net_ent_var *v = &g_evars[i];
        if (!gone[i] || !v->used || v->full != fulls[i]) continue;
        for (k = 0; k < nclear && !(clears[k].id == v->id && !_stricmp(clears[k].salt, v->salt)); k++) {}
        if (k == nclear) {
            memcpy(clears[nclear].salt, v->salt, sizeof clears[nclear].salt);
            clears[nclear].id = v->id;
            nclear++;
        }
        free(v->val);
        memset(v, 0, sizeof *v);
        g_evar_count--;
    }
    ReleaseSRWLockExclusive(&g_net_lock);
    mp = (g_ne && g_ne->is_multiplayer && g_ne->is_multiplayer()) ? 1 : 0;
    for (i = 0; mp && i < nclear; i++) {
        uint8_t pkt[5 + SH_NET_MAX_SALT_LEN + 4];
        size_t len = net_head(pkt, SH_NET_SUBOP_ENT_CLEAR, clears[i].salt);
        if (!len) continue;
        memcpy(pkt + len, &clears[i].id, 4);
        (void)net_send_custom_wire(pkt, len + 4, 0, 0xFFFFu);
    }
done:
    free(fulls);
    free(gone);
    free(clears);
}

/* ---- the session's people ------------------------------------------------------------------------------------ */

/* Reads the people (lobby order) into users[SH_NET_MAX_USERS] with their presence generations, and notes who came
 * back: a person absent at the last read who is present now starts a new presence. A session without lobby users has
 * one person, the local one (key 0). */
static int net_people_read(sh_net_user *users, uint32_t *gens)
{
    uint8_t seen[NET_PEOPLE_CAP];
    int n = (g_ne && g_ne->users) ? g_ne->users(users, SH_NET_MAX_USERS) : 0;
    int i, j;
    if (n < 0) n = 0;
    if (n > SH_NET_MAX_USERS) n = SH_NET_MAX_USERS;
    if (n == 0) {
        memset(&users[0], 0, sizeof users[0]);
        users[0].peer = -1;
        n = 1;
    }
    memset(seen, 0, sizeof seen);
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < n; i++) {
        int at = -1;
        for (j = 0; j < g_npeople; j++) if (g_people[j].key == users[i].key) { at = j; break; }
        if (at < 0) {
            if (g_npeople < NET_PEOPLE_CAP) at = g_npeople++;
            else for (j = 0; j < g_npeople; j++) if (!g_people[j].present && !seen[j]) { at = j; break; }
            if (at < 0) { gens[i] = 0; continue; }
            g_people[at].key = users[i].key;
            g_people[at].present = 0;
        }
        if (!g_people[at].present && !seen[at]) {
            g_people[at].gen = g_person_gen++;
            if (!g_person_gen) g_person_gen = 1;
        }
        seen[at] = 1;
        gens[i] = g_people[at].gen;
    }
    for (j = 0; j < g_npeople; j++) g_people[j].present = seen[j];
    ReleaseSRWLockExclusive(&g_net_lock);
    return n;
}

int sh_script_net_people(sh_net_user *out, uint32_t *gens, int cap)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t g[SH_NET_MAX_USERS];
    int n = net_people_read(users, g), i;
    if (n > cap) n = cap;
    for (i = 0; i < n; i++) {
        if (out) out[i] = users[i];
        if (gens) gens[i] = g[i];
    }
    return n;
}

int sh_script_net_person(uint32_t gen, sh_net_user *out)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t g[SH_NET_MAX_USERS];
    int n = net_people_read(users, g), i;
    for (i = 0; i < n && gen != 0; i++) {
        if (g[i] == gen) {
            if (out) *out = users[i];
            return 1;
        }
    }
    return 0;
}

void *sh_script_net_presence(uint32_t gen)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t g[SH_NET_MAX_USERS];
    void *at = NULL;
    int j;
    (void)net_people_read(users, g);
    AcquireSRWLockShared(&g_net_lock);
    for (j = 0; j < g_npeople && gen != 0; j++)
        if (g_people[j].present && g_people[j].gen == gen) { at = &g_people[j]; break; }
    ReleaseSRWLockShared(&g_net_lock);
    return at;
}

int sh_script_net_check_peer(lua_State *L, int idx, const char *call, sh_net_user *out)
{
    uint64_t key = 0;
    (void)sh_script_check_handle(L, idx, SH_API_KIND_PEER, call, &key);
    return key <= 0xFFFFFFFFu && sh_script_net_person((uint32_t)key, out);
}

int sh_script_net_is_peer(lua_State *L, int idx, uint32_t *gen)
{
    int kind = -1;
    uint64_t key = 0;
    if (sh_script_handle_at(L, idx, &kind, &key) != 2 || kind != SH_API_KIND_PEER) return 0;
    if (gen) *gen = (uint32_t)key;
    return 1;
}

int sh_script_net_slot_of(void *player)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t sid;
    int s;
    if (!player || !e || !e->spawn_id || !e->slot_spawn_id) return -1;
    sid = e->spawn_id(player);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return -1;
    for (s = 0; s < SH_NET_MAX_PLAYERS; s++) if (e->slot_spawn_id(s) == sid) return s;
    return -1;
}

void *sh_script_net_slot_player(int slot)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t sid;
    void *ent;
    if (slot < 0 || slot >= SH_NET_MAX_PLAYERS || !e || !e->slot_spawn_id || !e->resolve) return NULL;
    sid = e->slot_spawn_id(slot);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return NULL;
    ent = e->resolve(sid);
    return (ent && sh_script_api_kind(ent) == SH_SCRIPT_KIND_PLAYER) ? ent : NULL;
}

int sh_script_net_slot_key(int slot, uint64_t *key)
{
    uint64_t k = 0;
    if (slot < 0 || slot >= SH_NET_MAX_PLAYERS || !g_ne || !g_ne->slot_user) return 0;
    if (!g_ne->slot_user(slot, &k)) return 0;
    if (key) *key = k;
    return 1;
}

/* A player's peer index as every machine numbers it (-1 the host's people), through its slot's lobby user. */
static int net_player_index(void *player, int *out)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t gens[SH_NET_MAX_USERS];
    uint64_t key = 0;
    int slot = sh_script_net_slot_of(player), n, i;
    if (slot < 0 || !sh_script_net_slot_key(slot, &key)) return 0;
    n = net_people_read(users, gens);
    for (i = 0; i < n; i++) {
        if (users[i].key == key) {
            *out = users[i].peer;
            return 1;
        }
    }
    return 0;
}

/* ---- listeners ------------------------------------------------------------------------------------------------- */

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

/* A listener of `kind` on (salt, key[, net id]) calling the function at fn_idx; `nargs` -1 is untyped. */
static uint32_t listener_add(lua_State *L, int kind, const char *salt, const char *key, uint32_t net_id, int from,
                             int nargs, const uint8_t *args, int fn_idx)
{
    int i, slot = -1;
    uint32_t id;
    lua_State *main_L;
    fn_idx = lua_absindex(L, fn_idx);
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
    g_listeners[slot].kind = kind;
    _snprintf_s(g_listeners[slot].salt, sizeof g_listeners[slot].salt, _TRUNCATE, "%s", salt);
    _snprintf_s(g_listeners[slot].key, sizeof g_listeners[slot].key, _TRUNCATE, "%s", key);
    g_listeners[slot].net_id = net_id;
    g_listeners[slot].from = from;
    g_listeners[slot].nargs = nargs;
    if (nargs > 0 && args) memcpy(g_listeners[slot].args, args, (size_t)nargs);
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

/* A message a listener did not take: one line in its mod's log, at most once a second, with the count since. */
static void listener_drop(uint32_t id, lua_State *L, const char *channel, const char *why)
{
    uint64_t now = net_now_ms();
    uint32_t count = 0;
    int i, say = 0;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nlisteners; i++) {
        net_listener *l = &g_listeners[i];
        if (l->id != id) continue;
        l->dropped++;
        if (!l->warn_ms || now < l->warn_ms || now - l->warn_ms >= NET_DROP_LINE_MS) {
            say = 1;
            count = l->dropped;
            l->dropped = 0;
            l->warn_ms = now ? now : 1;
        }
        break;
    }
    ReleaseSRWLockExclusive(&g_net_lock);
    if (say && L) {
        char line[320];
        _snprintf_s(line, sizeof line, _TRUNCATE, "net.on \"%s\" dropped %u message%s: %s", channel, (unsigned)count,
                    count == 1 ? "" : "s", why);
        lua_warning(L, line, 0);
    }
}

static const char *net_tag_name(uint8_t tag)
{
    switch (tag) {
    case SH_NET_TAG_NIL:    return "nil";
    case SH_NET_TAG_FALSE:
    case SH_NET_TAG_TRUE:   return "a boolean";
    case SH_NET_TAG_NUMBER: return "a number";
    case SH_NET_TAG_INT:    return "an integer";
    case SH_NET_TAG_STRING: return "a string";
    case SH_NET_TAG_VEC3:   return "a vec3";
    case SH_NET_TAG_TABLE:  return "a table";
    case SH_NET_TAG_ENTITY: return "an entity";
    default:                return "an unknown value";
    }
}

/* Whether one value (tag at `v`) is of type `type`: 1, or 0 with *why. An entity value must exist on this machine
 * (a player one must be a player); an optional type also takes nil and an entity that does not exist here. */
static int net_arg_fits(uint8_t type, const uint8_t *v, int pos, char *why, size_t cap)
{
    int opt = (type & NET_ARG_OPTIONAL) != 0, t = type & ~NET_ARG_OPTIONAL;
    uint8_t tag = v[0];
    const char *want = (t > 0 && t <= NET_ARG_PLAYER) ? k_net_arg_names[t] : "?";
    void *ent = NULL;
    if (tag == SH_NET_TAG_NIL) {
        if (opt || t == NET_ARG_NIL) return 1;
        _snprintf_s(why, cap, _TRUNCATE, "value %d should be of type %s, got nil", pos, want);
        return 0;
    }
    switch (t) {
    case NET_ARG_ANY:     return 1;
    case NET_ARG_BOOLEAN: if (tag == SH_NET_TAG_TRUE || tag == SH_NET_TAG_FALSE) return 1; break;
    case NET_ARG_NUMBER:  if (tag == SH_NET_TAG_NUMBER || tag == SH_NET_TAG_INT) return 1; break;
    case NET_ARG_INTEGER:
        if (tag == SH_NET_TAG_INT) return 1;
        if (tag == SH_NET_TAG_NUMBER) {
            double d;
            memcpy(&d, v + 1, sizeof d);
            if (d == floor(d) && d >= -9.2233720368547758e18 && d < 9.2233720368547758e18) return 1;
        }
        break;
    case NET_ARG_STRING:  if (tag == SH_NET_TAG_STRING) return 1; break;
    case NET_ARG_VEC3:    if (tag == SH_NET_TAG_VEC3) return 1; break;
    case NET_ARG_TABLE:   if (tag == SH_NET_TAG_TABLE || tag == SH_NET_TAG_VEC3) return 1; break;
    case NET_ARG_ENTITY:
    case NET_ARG_PLAYER:
        if (tag != SH_NET_TAG_ENTITY) break;
        {
            uint32_t id;
            memcpy(&id, v + 1, sizeof id);
            ent = net_entity_of(id);
        }
        if (!ent) {
            if (opt) return 1;
            _snprintf_s(why, cap, _TRUNCATE, "value %d names an entity that does not exist on this machine", pos);
            return 0;
        }
        if (t == NET_ARG_ENTITY || sh_script_api_kind(ent) == SH_SCRIPT_KIND_PLAYER) return 1;
        _snprintf_s(why, cap, _TRUNCATE, "value %d should be a player, got another entity", pos);
        return 0;
    default: break;
    }
    _snprintf_s(why, cap, _TRUNCATE, "value %d should be of type %s, got %s", pos, want, net_tag_name(tag));
    return 0;
}

/* Whether `nvals` encoded values fit a typed listener's `nargs` types: 1, or 0 with *why. Trailing nils past the
 * types do not count, and a missing value is nil. */
static int net_check_args(const uint8_t *vals, size_t len, int nvals, int nargs, const uint8_t *args,
                          char *why, size_t cap)
{
    net_buf_r r;
    int i, last = 0;
    r.buf = vals;
    r.len = len;
    r.pos = 0;
    r.err = 0;
    for (i = 0; i < nvals; i++) {
        size_t start = r.pos;
        if (!validate_typed_val(&r, 0)) { _snprintf_s(why, cap, _TRUNCATE, "it is not well formed"); return 0; }
        if (vals[start] != SH_NET_TAG_NIL) last = i + 1;
        if (i < nargs && !net_arg_fits(args[i], vals + start, i + 1, why, cap)) return 0;
    }
    if (last > nargs) {
        _snprintf_s(why, cap, _TRUNCATE, "it carries %d values and the channel takes %d", last, nargs);
        return 0;
    }
    for (; i < nargs; i++) {
        uint8_t nil = SH_NET_TAG_NIL;
        if (!net_arg_fits(args[i], &nil, i + 1, why, cap)) return 0;
    }
    return 1;
}

typedef struct net_dispatch_ctx {
    uint32_t       listener_id;
    int            kind;
    int            sender_peer;
    const char    *key;
    uint32_t       net_id;
    const uint8_t *vals;
    size_t         len;
    int            nvals;
    int            nargs;
    const uint8_t *args;
} net_dispatch_ctx;

/* net.on: fn(sender, values..., channel); net.on_var: fn(value, key); on.net_var: fn(entity, value, key). A typed
 * listener gets exactly its types' count of values (nil for those not sent). */
static int net_dispatch_job(lua_State *L)
{
    const net_dispatch_ctx *ctx = (const net_dispatch_ctx *)lua_touserdata(L, 1);
    net_buf_r r;
    int base, give, i;
    if (lua_getfield(L, LUA_REGISTRYINDEX, SHS_REG_NET_CBS) != LUA_TTABLE) {
        lua_pop(L, 1);
        return 0;
    }
    if (lua_rawgeti(L, -1, (lua_Integer)ctx->listener_id) != LUA_TFUNCTION) {
        lua_pop(L, 2);
        return 0;
    }
    lua_remove(L, -2);
    base = lua_gettop(L);
    r.buf = ctx->vals;
    r.len = ctx->len;
    r.pos = 0;
    r.err = 0;
    if (ctx->kind == NET_LISTEN_ENT) {
        void *ent = net_entity_of(ctx->net_id);
        if (!ent) { lua_settop(L, base - 1); return 0; }
        sh_script_api_push_engine_entity(L, ent);
    } else if (ctx->kind == NET_LISTEN_MSG) {
        lua_pushinteger(L, (lua_Integer)ctx->sender_peer);
    }
    give = ctx->nargs >= 0 ? ctx->nargs : ctx->nvals;
    for (i = 0; i < give; i++) {
        if (i >= ctx->nvals) { lua_pushnil(L); continue; }
        if (!decode_lua_val(L, &r, 0) || r.err) { lua_settop(L, base - 1); return 0; }
        if (ctx->nargs >= 0 && (ctx->args[i] & ~NET_ARG_OPTIONAL) == NET_ARG_INTEGER && lua_type(L, -1) == LUA_TNUMBER &&
            !lua_isinteger(L, -1)) {
            lua_Integer iv = 0;
            if (lua_numbertointeger(lua_tonumber(L, -1), &iv)) {
                lua_pop(L, 1);
                lua_pushinteger(L, iv);
            }
        }
    }
    lua_pushstring(L, ctx->key);
    lua_call(L, lua_gettop(L) - base, 0);
    return 0;
}

/* Calls the listeners of `kind` on (salt, key[, net id]) with `nvals` encoded values. A channel's `from` and types
 * are checked first; what a listener does not take goes to its mod's log (listener_drop). */
static void dispatch_listeners(int kind, int sender_peer, int from_host, const char *salt, const char *key,
                               uint32_t net_id, const uint8_t *vals, size_t len, int nvals)
{
    typedef struct pick { uint32_t id; lua_State *L; int from; int nargs; uint8_t args[SH_NET_MAX_ARGS]; } pick;
    pick picks[64];
    int n = 0, i;
    if (t_net_dispatch_depth >= NET_MAX_DISPATCH_DEP || nvals < 0) return;
    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < g_nlisteners && n < 64; i++) {
        const net_listener *l = &g_listeners[i];
        if (!l->id || l->kind != kind || strcmp(l->key, key) != 0 || _stricmp(l->salt, salt) != 0) continue;
        if (kind == NET_LISTEN_ENT && l->net_id != net_id) continue;
        picks[n].id = l->id;
        picks[n].L = l->L;
        picks[n].from = l->from;
        picks[n].nargs = l->nargs;
        memcpy(picks[n].args, l->args, sizeof picks[n].args);
        n++;
    }
    ReleaseSRWLockShared(&g_net_lock);

    t_net_dispatch_depth++;
    for (i = 0; i < n; i++) {
        net_dispatch_ctx ctx;
        char why[160];
        int still_live = 0, j;
        AcquireSRWLockShared(&g_net_lock);
        for (j = 0; j < g_nlisteners; j++) {
            if (g_listeners[j].id == picks[i].id && g_listeners[j].L == picks[i].L) { still_live = 1; break; }
        }
        ReleaseSRWLockShared(&g_net_lock);
        if (!still_live) continue;
        if (kind == NET_LISTEN_MSG) {
            if (picks[i].from == NET_FROM_HOST && !from_host) {
                listener_drop(picks[i].id, picks[i].L, key, "it came from a client and the channel takes the host's only");
                continue;
            }
            if (picks[i].from == NET_FROM_CLIENT && from_host) {
                listener_drop(picks[i].id, picks[i].L, key, "it came from the host and the channel takes clients' only");
                continue;
            }
            why[0] = '\0';
            if (picks[i].nargs >= 0 &&
                !net_check_args(vals, len, nvals, picks[i].nargs, picks[i].args, why, sizeof why)) {
                listener_drop(picks[i].id, picks[i].L, key, why);
                continue;
            }
        }
        ctx.listener_id = picks[i].id;
        ctx.kind = kind;
        ctx.sender_peer = sender_peer;
        ctx.key = key;
        ctx.net_id = net_id;
        ctx.vals = vals;
        ctx.len = len;
        ctx.nvals = nvals;
        ctx.nargs = kind == NET_LISTEN_MSG ? picks[i].nargs : -1;
        ctx.args = picks[i].args;
        (void)sh_script_call_on_state(picks[i].L, net_dispatch_job, &ctx);
    }
    t_net_dispatch_depth--;
}

/* A frame this machine sent to itself (net.send "all" or "local"): the sender is this machine's own number. */
static void net_dispatch_local(const uint8_t *pkt, size_t len)
{
    sh_net_custom_hdr hdr;
    int me = (g_ne && g_ne->local_peer) ? g_ne->local_peer() : -1;
    int from_host = !net_is_client_now();
    if (!sh_net_custom_parse_header(pkt, len, &hdr)) return;
    if (hdr.subop == SH_NET_SUBOP_MSG)
        dispatch_listeners(NET_LISTEN_MSG, me, from_host, hdr.salt, hdr.channel, 0,
                           pkt + hdr.payload_off, len - hdr.payload_off, 1);
    else if (hdr.subop == SH_NET_SUBOP_CALL)
        dispatch_listeners(NET_LISTEN_MSG, me, from_host, hdr.salt, hdr.channel, 0,
                           pkt + hdr.payload_off + 1, len - hdr.payload_off - 1, pkt[hdr.payload_off]);
}

/* A batch's pairs: VAR_SYNC (key, value) or ENT_SYNC (net id, key, value). Validates the whole batch (apply 0), then
 * stores it (apply 1) or calls the listeners of each pair (apply 2). */
static int net_walk_sync(int ent, const char *salt, const uint8_t *pkt, size_t len, size_t off, int apply,
                         int sender, int from_host)
{
    net_buf_r r;
    uint8_t pairs = 0, i;
    r.buf = pkt;
    r.len = len;
    r.pos = off;
    r.err = 0;
    if (!nbr_u8(&r, &pairs) || pairs > NET_MAX_SYNC_PAIRS) return 0;
    for (i = 0; i < pairs; i++) {
        uint8_t klen = 0;
        uint32_t id = 0;
        char key[SH_NET_MAX_CHANNEL_LEN + 1];
        size_t val_start;
        if (ent && (!nbr_bytes(&r, &id, sizeof id) || !sh_net_valid_id(id))) return 0;
        if (!nbr_u8(&r, &klen) || klen == 0 || klen > SH_NET_MAX_CHANNEL_LEN) return 0;
        if (!nbr_bytes(&r, key, klen)) return 0;
        key[klen] = '\0';
        val_start = r.pos;
        if (!validate_typed_val(&r, 0)) return 0;
        if (apply == 1) {
            if (ent) (void)evar_set(salt, id, 0, key, r.buf + val_start, r.pos - val_start);
            else net_var_store_set(salt, key, r.buf + val_start, r.pos - val_start);
        } else if (apply == 2) {
            dispatch_listeners(ent ? NET_LISTEN_ENT : NET_LISTEN_VAR, sender, from_host, salt, key, id,
                               r.buf + val_start, r.pos - val_start, 1);
        }
    }
    return !r.err && r.pos == r.len;
}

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
    const uint8_t *body;
    size_t body_len;
    /* A queued call must still have the same direction and upstream
     * when it reaches Lua. Only normalize the host after this check. */
    int sender = pkt->from_host ? -1 : pkt->sender_peer;
    if (net_is_client_now() != pkt->from_host || net_from_host(pkt->sender_peer) != pkt->from_host) return;
    if (mag_frame(pkt->data, pkt->len)) {
        sh_mag_message m;
        memcpy(&m, pkt->data + 5, sizeof m);
        if (sh_mag_valid(&m, net_is_client_now(), pkt->from_host)) {
#ifndef SH_SCRIPT_PURE
            sh_weapon_receive_magazine(pkt->sender_peer, &m);
#endif
        }
        return;
    }
    if (!sh_net_custom_parse_header(pkt->data, pkt->len, &hdr)) return;
    body = pkt->data + hdr.payload_off;
    body_len = pkt->len - hdr.payload_off;
    switch (hdr.subop) {
    case SH_NET_SUBOP_SYNC_REQ:
        /* Answer only when the owner drains the receive queue. A peer may
         * have left between receipt and this tick. */
        if (pkt->sender_peer >= 0 && pkt->sender_peer < SH_NET_MAX_PEERS)
            (void)sh_script_net_sync_vars(hdr.salt, (uint16_t)(1u << (unsigned)pkt->sender_peer));
        break;
    case SH_NET_SUBOP_MSG:
        dispatch_listeners(NET_LISTEN_MSG, sender, pkt->from_host, hdr.salt, hdr.channel, 0, body, body_len, 1);
        break;
    case SH_NET_SUBOP_CALL:
        dispatch_listeners(NET_LISTEN_MSG, sender, pkt->from_host, hdr.salt, hdr.channel, 0, body + 1,
                           body_len - 1, body[0]);
        break;
    case SH_NET_SUBOP_VAR_SET:
        dispatch_listeners(NET_LISTEN_VAR, sender, pkt->from_host, hdr.salt, hdr.channel, 0, body, body_len, 1);
        break;
    case SH_NET_SUBOP_ENT_SET: {
        uint32_t id;
        memcpy(&id, body, sizeof id);
        dispatch_listeners(NET_LISTEN_ENT, sender, pkt->from_host, hdr.salt, hdr.channel, id, body + 4,
                           body_len - 4, 1);
        break;
    }
    case SH_NET_SUBOP_VAR_SYNC:
    case SH_NET_SUBOP_ENT_SYNC:
        (void)net_walk_sync(hdr.subop == SH_NET_SUBOP_ENT_SYNC, hdr.salt, pkt->data, pkt->len, hdr.payload_off, 2,
                            sender, pkt->from_host);
        break;
    default:
        break;
    }
}

/* ---- the late joiner's state --------------------------------------------------------------------------------- */

/* One batch of a job's current phase into pkt, advancing its cursor (and its phase once the phase's entries are
 * done). The length, or 0 when the batch is empty. Lock held. */
static size_t net_sync_pack_locked(net_sync_job *j, uint8_t *pkt)
{
    int ent = j->phase == 1;
    size_t pos = net_head(pkt, ent ? SH_NET_SUBOP_ENT_SYNC : SH_NET_SUBOP_VAR_SYNC, j->salt), count_pos;
    int total = ent ? g_nevars : g_nvars;
    uint8_t pairs = 0;
    if (!pos) { j->phase = 2; j->done_ms = net_now_ms(); return 0; }
    count_pos = pos++;
    while (j->cursor < total) {
        const char *salt = ent ? g_evars[j->cursor].salt : g_vars[j->cursor].salt;
        int used = ent ? g_evars[j->cursor].used : g_vars[j->cursor].used;
        if (used && !_stricmp(salt, j->salt)) {
            const char *key = ent ? g_evars[j->cursor].key : g_vars[j->cursor].key;
            const uint8_t *val = ent ? g_evars[j->cursor].val : g_vars[j->cursor].val;
            size_t vlen = ent ? g_evars[j->cursor].val_len : g_vars[j->cursor].val_len;
            size_t klen = strlen(key), need = (ent ? 4u : 0u) + 1u + klen + vlen;
            if (pos + need > SH_NET_CUSTOM_MAX_PACKET || pairs >= NET_MAX_SYNC_PAIRS) {
                if (pairs == 0) { j->cursor++; continue; }   /* cannot travel at all */
                break;
            }
            if (ent) { memcpy(pkt + pos, &g_evars[j->cursor].id, 4); pos += 4; }
            pkt[pos++] = (uint8_t)klen;
            memcpy(pkt + pos, key, klen);
            pos += klen;
            memcpy(pkt + pos, val, vlen);
            pos += vlen;
            pairs++;
        }
        j->cursor++;
    }
    if (j->cursor >= total) {
        j->phase++;
        j->cursor = 0;
        if (j->phase >= 2) j->done_ms = net_now_ms();
    }
    pkt[count_pos] = pairs;
    return pairs ? pos : 0;
}

/* Sends what job `i` owes while its peer's local queue is at most half full; the pump resumes it. A job whose peer
 * left ends (and a finished one is forgotten then, so the peer's return asks afresh). */
static void net_sync_advance(int i)
{
    for (;;) {
        uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET];
        size_t len;
        int peer;
        AcquireSRWLockExclusive(&g_net_lock);
        if (!g_sync_jobs[i].used) { ReleaseSRWLockExclusive(&g_net_lock); return; }
        peer = g_sync_jobs[i].peer;
        if (g_ne && g_ne->peer_unacked && tx_unacked(peer) < 0) {
            g_sync_jobs[i].used = 0;
            ReleaseSRWLockExclusive(&g_net_lock);
            return;
        }
        if (g_sync_jobs[i].phase >= 2 || g_tx[peer].bytes > SH_NET_TX_QUEUE_BYTES / 2u) {
            ReleaseSRWLockExclusive(&g_net_lock);
            return;
        }
        len = net_sync_pack_locked(&g_sync_jobs[i], pkt);
        ReleaseSRWLockExclusive(&g_net_lock);
        if (len) (void)net_send_custom_wire(pkt, len, 0, (uint16_t)(1u << (unsigned)peer));
    }
}

static void net_sync_advance_all(void)
{
    int jobs[NET_SYNC_JOBS], count = 0;
    if (net_is_client_now()) return;
    /* Take the lock once for the idle case. A finished job also expires
     * when its connection drops, even if no removal arrived. */
    AcquireSRWLockShared(&g_net_lock);
    for (int i = 0; i < NET_SYNC_JOBS; i++)
        if (g_sync_jobs[i].used) jobs[count++] = i;
    ReleaseSRWLockShared(&g_net_lock);
    for (int i = 0; i < count; i++) net_sync_advance(jobs[i]);
}

/* A job for `peer` and `salt`, unless one runs or finished less than NET_SYNC_REPEAT_MS ago. 1 when one runs. */
static int net_sync_schedule(int peer, const char *salt)
{
    uint64_t now = net_now_ms();
    int i, slot = -1, oldest = -1;
    if (peer < 0 || peer >= SH_NET_MAX_PEERS || !salt || !salt[0] || strlen(salt) > SH_NET_MAX_SALT_LEN) return 0;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < NET_SYNC_JOBS; i++) {
        net_sync_job *j = &g_sync_jobs[i];
        if (!j->used) { if (slot < 0) slot = i; continue; }
        if (j->peer == peer && !_stricmp(j->salt, salt)) {
            if (j->phase < 2 || (now >= j->done_ms && now - j->done_ms < NET_SYNC_REPEAT_MS)) {
                ReleaseSRWLockExclusive(&g_net_lock);
                return 1;
            }
            slot = i;
            oldest = -1;
            break;
        }
        if (j->phase >= 2 && (oldest < 0 || j->done_ms < g_sync_jobs[oldest].done_ms)) oldest = i;
    }
    if (slot < 0) slot = oldest;
    if (slot >= 0) {
        net_sync_job *j = &g_sync_jobs[slot];
        memset(j, 0, sizeof *j);
        j->used = 1;
        j->peer = peer;
        _snprintf_s(j->salt, sizeof j->salt, _TRUNCATE, "%s", salt);
    }
    ReleaseSRWLockExclusive(&g_net_lock);
    return slot >= 0;
}

int sh_script_net_sync_pending(int peer)
{
    int i, pending = 0;
    AcquireSRWLockShared(&g_net_lock);
    for (i = 0; i < NET_SYNC_JOBS; i++)
        if (g_sync_jobs[i].used && g_sync_jobs[i].peer == peer && g_sync_jobs[i].phase < 2) pending = 1;
    ReleaseSRWLockShared(&g_net_lock);
    return pending;
}

/* The client: this mod's state is asked of the host once its scripts run (open_net records the mod). */
static void net_sync_want_add(const char *salt)
{
    int i;
    if (!salt || !salt[0] || strlen(salt) > SH_NET_MAX_SALT_LEN) return;
    AcquireSRWLockExclusive(&g_net_lock);
    for (i = 0; i < g_nsync_wants && _stricmp(g_sync_wants[i].salt, salt) != 0; i++) {}
    if (i == g_nsync_wants && g_nsync_wants < NET_SYNC_WANTS) {
        _snprintf_s(g_sync_wants[i].salt, sizeof g_sync_wants[i].salt, _TRUNCATE, "%s", salt);
        g_sync_wants[i].sent = 0;
        g_nsync_wants++;
    }
    ReleaseSRWLockExclusive(&g_net_lock);
}

static void net_sync_send_wants(void)
{
    int i;
    if (!net_is_client_now() || !g_ne || !g_ne->send_custom) return;
    if (g_ne->is_multiplayer && !g_ne->is_multiplayer()) return;
    if (!g_ne->host_peer || g_ne->host_peer() < 0) return;
    for (i = 0; i < NET_SYNC_WANTS; i++) {
        uint8_t pkt[5 + SH_NET_MAX_SALT_LEN];
        size_t len = 0;
        AcquireSRWLockShared(&g_net_lock);
        if (i < g_nsync_wants && !g_sync_wants[i].sent) len = net_head(pkt, SH_NET_SUBOP_SYNC_REQ, g_sync_wants[i].salt);
        ReleaseSRWLockShared(&g_net_lock);
        if (!len) continue;
        net_ensure_recv_hook();
        if (net_send_custom_wire(pkt, len, 1, 0)) {
            AcquireSRWLockExclusive(&g_net_lock);
            g_sync_wants[i].sent = 1;
            ReleaseSRWLockExclusive(&g_net_lock);
        }
    }
}

static void finish_joins(void);

/* ---- the pump -------------------------------------------------------------------------------------------------- */

void sh_script_net_pump(void)
{
    sh_script_net_drain();
    net_sync_advance_all();
    if (!sh_script_on_owner_thread() || !sh_script_started()) return;
    if (t_net_dispatch_depth >= NET_MAX_DISPATCH_DEP) return;

    {
        /* Presence is noted on every read; reading it here too sees a person who left and came back between a mod's
         * reads. */
        uint64_t now = net_now_ms();
        if (!g_people_ms || now < g_people_ms || now - g_people_ms >= NET_PEOPLE_REFRESH_MS) {
            sh_net_user users[SH_NET_MAX_USERS];
            uint32_t gens[SH_NET_MAX_USERS];
            g_people_ms = now ? now : 1;
            (void)net_people_read(users, gens);
        }
    }
    finish_joins();
    net_sync_send_wants();
    evar_check_removed();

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

/* Replicated state is the host's: a write is accepted only from the host's peer index in this peer's lobby (a host
 * has none, so it accepts no remote write). */
static int net_from_host(int sender_peer)
{
    int host = (g_ne && g_ne->host_peer) ? g_ne->host_peer() : -1;
    return host >= 0 && sender_peer == host;
}

/* `n` well-formed values from r's position to the end. */
static int net_values_end(net_buf_r *r, int n)
{
    int i;
    for (i = 0; i < n; i++) if (!validate_typed_val(r, 0)) return 0;
    return !r->err && r->pos == r->len;
}

static int receive_data(int sender_peer, const uint8_t *pkt, size_t len)
{
    sh_net_custom_hdr hdr;
    net_buf_r r;
    int from_host, sender, queue = 1;
    if (!pkt || (unsigned)sender_peer >= SH_NET_MAX_PEERS) return 0;
    from_host = net_from_host(sender_peer);
    /* A client has exactly one upstream. In particular a non-host must
     * never be presented to Lua as peer -1, even for ordinary messages. */
    if (net_is_client_now() != from_host) return 0;
    if (len == 6 && pkt[0] == SH_NET_CUSTOM_MAGIC_0 && pkt[1] == SH_NET_CUSTOM_MAGIC_1 &&
        pkt[2] == SH_NET_CUSTOM_VERSION && pkt[3] == SH_NET_SUBOP_INPUT_MODS && !pkt[4]) {
        if (from_host) return 0;
        AcquireSRWLockExclusive(&g_net_lock);
        g_peer_input_mods[sender_peer] = (uint8_t)(pkt[5] & SH_NET_MOD_ALL);
        ReleaseSRWLockExclusive(&g_net_lock);
        return 1;
    }
    if (len >= 6 && pkt[0] == SH_NET_CUSTOM_MAGIC_0 && pkt[1] == SH_NET_CUSTOM_MAGIC_1 &&
        pkt[2] == SH_NET_CUSTOM_VERSION && pkt[3] == SH_NET_SUBOP_SKIN && !pkt[4]) {
        if (!g_skin_fn || (unsigned)sender_peer >= SH_NET_MAX_PEERS) return 0;
        if (!net_is_client_now()) {
            if (from_host || len != 6 || pkt[5] != 255) return 0;
            g_skin_fn(sender_peer, 0, 0, NULL);
        } else {
            if (!from_host || pkt[5] >= SH_SKIN_SLOTS || len < 12 || len > 10 + SH_SKIN_KEY_CAP ||
                pkt[len - 1] || memchr(pkt + 10, 0, len - 11)) return 0;
            uint32_t id;
            memcpy(&id, pkt + 6, sizeof id);
            if (!sh_net_valid_id(id)) return 0;
            g_skin_fn(sender_peer, pkt[5], id, (const char *)pkt + 10);
        }
        return 1;
    }
    if (len >= 6 && pkt[0] == SH_NET_CUSTOM_MAGIC_0 && pkt[1] == SH_NET_CUSTOM_MAGIC_1 &&
        pkt[2] == SH_NET_CUSTOM_VERSION && pkt[3] == SH_NET_SUBOP_HUD && !pkt[4]) {
        if (!g_hud_fn || (unsigned)sender_peer >= SH_NET_MAX_PEERS) return 0;
        if (!net_is_client_now()) {
            if (from_host || len != 6 || pkt[5] != 255) return 0;
            g_hud_fn(sender_peer, 0, 0, NULL);
        } else {
            uint32_t id;
            sh_hud_keys keys = {0};
            if (!from_host || pkt[5] >= SH_HUD_SLOTS || len < 16 || len > 10 + sizeof keys) return 0;
            memcpy(&id, pkt + 6, sizeof id);
            if (!sh_net_valid_id(id)) return 0;
            size_t pos = 10;
            for (int k = 0; k < HUD_KINDS; k++) {
                const uint8_t *end = memchr(pkt + pos, 0, len - pos);
                if (!end) return 0;
                size_t n = (size_t)(end - (pkt + pos));
                if (!n || n >= SH_HUD_KEY_CAP) return 0;
                memcpy(keys.value[k], pkt + pos, n);
                pos += n + 1;
            }
            if (pos != len) return 0;
            g_hud_fn(sender_peer, pkt[5], id, &keys);
        }
        return 1;
    }
    /* Magazine replies must retain the physical host index for the second
     * direction check on the owner thread. Only Lua sees the host as -1. */
    if (mag_frame(pkt, len)) {
        sh_mag_message m;
        if (sender_peer < 0 || sender_peer >= SH_NET_MAX_PEERS) return 0;
        memcpy(&m, pkt + 5, sizeof m);
        if (!sh_mag_valid(&m, net_is_client_now(), from_host)) return 0;
        goto enqueue;
    }
    if (!sh_net_custom_parse_header(pkt, len, &hdr)) return 0;
    /* Senders are numbered as every machine numbers them: the host -1, a client its peer index on the host. */
    sender = from_host ? -1 : sender_peer;
    r.buf = pkt;
    r.len = len;
    r.pos = hdr.payload_off;
    r.err = 0;

    switch (hdr.subop) {
    case SH_NET_SUBOP_MSG:
        if (!net_values_end(&r, 1)) return 0;
        break;
    case SH_NET_SUBOP_CALL: {
        uint8_t count = 0;
        if (!nbr_u8(&r, &count) || count > SH_NET_MAX_ARGS || !net_values_end(&r, count)) return 0;
        break;
    }
    case SH_NET_SUBOP_VAR_SET:
        if (!from_host || !net_values_end(&r, 1)) return 0;
        net_var_store_set(hdr.salt, hdr.channel, pkt + hdr.payload_off, len - hdr.payload_off);
        break;
    case SH_NET_SUBOP_VAR_SYNC:
    case SH_NET_SUBOP_ENT_SYNC: {
        int ent = hdr.subop == SH_NET_SUBOP_ENT_SYNC;
        if (!from_host || !net_walk_sync(ent, hdr.salt, pkt, len, hdr.payload_off, 0, sender, from_host)) return 0;
        (void)net_walk_sync(ent, hdr.salt, pkt, len, hdr.payload_off, 1, sender, from_host);
        break;
    }
    case SH_NET_SUBOP_ENT_SET: {
        uint32_t id = 0;
        size_t start;
        if (!from_host || !nbr_bytes(&r, &id, sizeof id) || !sh_net_valid_id(id)) return 0;
        start = r.pos;
        if (!net_values_end(&r, 1)) return 0;
        (void)evar_set(hdr.salt, id, 0, hdr.channel, pkt + start, len - start);
        break;
    }
    case SH_NET_SUBOP_ENT_CLEAR: {
        uint32_t id = 0;
        if (!from_host || !nbr_bytes(&r, &id, sizeof id) || !sh_net_valid_id(id)) return 0;
        evar_drop(hdr.salt, id);
        queue = 0;
        break;
    }
    case SH_NET_SUBOP_SYNC_REQ:
        if (net_is_client_now() || sender_peer < 0 || sender_peer >= SH_NET_MAX_PEERS) return 0;
        /* The owner thread sends the snapshot through dispatch_rx_packet. */
        break;
    default:
        return 0;
    }

enqueue:
    if (queue) {
        AcquireSRWLockExclusive(&g_net_lock);
        if (!g_rx_queue) g_rx_queue = (net_rx_pkt *)calloc(NET_MAX_RX_QUEUE, sizeof *g_rx_queue);
        if (g_rx_queue && g_rx_count < NET_MAX_RX_QUEUE) {
            int tail = (g_rx_head + g_rx_count) % NET_MAX_RX_QUEUE;
            g_rx_queue[tail].sender_peer = sender_peer;
            g_rx_queue[tail].from_host = from_host;
            g_rx_queue[tail].len = len;
            memcpy(g_rx_queue[tail].data, pkt, len);
            g_rx_count++;
        }
        ReleaseSRWLockExclusive(&g_net_lock);
    }

    if (sh_script_on_owner_thread() && sh_script_started() &&
        t_net_dispatch_depth < NET_MAX_DISPATCH_DEP) {
        sh_script_net_pump();
    }
    return 1;
}

int sh_script_net_receive_raw(int sender_peer, const uint8_t *pkt, size_t len)
{
    if (!pkt || len < 6 || len > SH_NET_CUSTOM_MAX_PACKET) return 0;
    if (pkt[3] != SH_NET_SUBOP_BATCH) return receive_data(sender_peer, pkt, len);
    if (pkt[0] != SH_NET_CUSTOM_MAGIC_0 || pkt[1] != SH_NET_CUSTOM_MAGIC_1 ||
        pkt[2] != SH_NET_CUSTOM_VERSION || pkt[4]) return 0;
    /* Validate the entire envelope before dispatch. Each leaf still goes
     * through its ordinary direction, scope, identity and payload checks. */
    int accepted = 1;
    for (int pass = 0; pass < 2; pass++) {
        unsigned leaves = 0;
        for (size_t pos = 5; pos < len;) {
            if (len - pos < 2) return 0;
            size_t n = pkt[pos] | ((size_t)pkt[pos + 1] << 8);
            pos += 2;
            if (n < 6 || n > len - pos || pkt[pos] != SH_NET_CUSTOM_MAGIC_0 ||
                pkt[pos + 1] != SH_NET_CUSTOM_MAGIC_1 || pkt[pos + 2] != SH_NET_CUSTOM_VERSION ||
                pkt[pos + 3] == SH_NET_SUBOP_BATCH || pkt[pos + 3] == SH_NET_SUBOP_PRODUCT) return 0;
            /* A stale leaf must not swallow a later inventory or HUD update. */
            if (pass && !receive_data(sender_peer, pkt + pos, n)) accepted = 0;
            leaves++;
            pos += n;
        }
        if (leaves < 2) return 0;
    }
    return accepted;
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

int sh_skin_client(void) { return net_is_client_now(); }

int sh_player_hud_send(int peer, unsigned slot, uint32_t id, const sh_hud_keys *keys)
{
    uint8_t pkt[10 + sizeof *keys] = {
        SH_NET_CUSTOM_MAGIC_0, SH_NET_CUSTOM_MAGIC_1, SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_HUD, 0, 255
    };
    int client = net_is_client_now();
    if (!g_ne || !g_ne->is_multiplayer || peer >= SH_NET_MAX_PEERS) return 0;
    if (!g_ne->is_multiplayer()) return !client;
    size_t len = 6;
    if (client) {
        if (keys) return 0;
    } else {
        if (!SH_NET_IS_NETWORKED(id) || !keys || slot >= SH_HUD_SLOTS) return 0;
        pkt[5] = (uint8_t)slot;
        id &= SH_NET_ID_MASK;
        memcpy(pkt + 6, &id, sizeof id);
        len = 10;
        for (int k = 0; k < HUD_KINDS; k++) {
            size_t n = strnlen(keys->value[k], SH_HUD_KEY_CAP);
            if (!n || n >= SH_HUD_KEY_CAP) return 0;
            memcpy(pkt + len, keys->value[k], n + 1);
            len += n + 1;
        }
    }
    net_ensure_recv_hook();
    return net_send_custom_wire(pkt, len, client, client ? 0 : peer < 0 ? 0xFFFFu : (uint16_t)(1u << peer));
}

int sh_skin_send(int peer, unsigned slot, uint32_t id, const char *key)
{
    uint8_t pkt[10 + SH_SKIN_KEY_CAP] = {
        SH_NET_CUSTOM_MAGIC_0, SH_NET_CUSTOM_MAGIC_1, SH_NET_CUSTOM_VERSION, SH_NET_SUBOP_SKIN, 0, 255
    };
    int client = net_is_client_now();
    if (!g_ne || !g_ne->is_multiplayer || peer >= SH_NET_MAX_PEERS) return 0;
    if (!g_ne->is_multiplayer()) return !client;
    size_t len = 6;
    if (client) {
        if (key) return 0;
    } else {
        if (!SH_NET_IS_NETWORKED(id) || !key || !*key || strlen(key) >= SH_SKIN_KEY_CAP || slot >= SH_SKIN_SLOTS) return 0;
        pkt[5] = (uint8_t)slot;
        id &= SH_NET_ID_MASK;
        memcpy(pkt + 6, &id, sizeof id);
        len = 11 + strlen(key);
        memcpy(pkt + 10, key, len - 10);
    }
    net_ensure_recv_hook();
    return net_send_custom_wire(pkt, len, client, client ? 0 : peer < 0 ? 0xFFFFu : (uint16_t)(1u << peer));
}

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
    int p, any = 0;
    if (!salt || !salt[0] || peer_mask == 0 || net_is_client_now()) return 0;
    for (p = 0; p < SH_NET_MAX_PEERS; p++) {
        if (!(peer_mask & (uint16_t)(1u << (unsigned)p))) continue;
        if (g_ne && g_ne->peer_unacked && g_ne->peer_unacked(p) < 0) continue;
        if (net_sync_schedule(p, salt)) any = 1;
    }
    net_sync_advance_all();
    return any;
}

static int net_is_client_now(void)
{
    if (sh_script_realm() == SH_API_REALM_CLIENT) return 1;
    if (g_ne && g_ne->is_host && !g_ne->is_host()) return 1;
    return 0;
}

/* ---- lobby and map transitions ---- */

static uint32_t net_generation(uint64_t key, int *peer)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t gens[SH_NET_MAX_USERS];
    int n = net_people_read(users, gens);
    for (int i = 0; i < n; i++) {
        if (users[i].key != key) continue;
        if (peer) *peer = users[i].peer;
        return gens[i];
    }
    return 0;
}

typedef struct net_presence_event {
    uint32_t gen;
    const char *reason;
} net_presence_event;

static int push_presence(lua_State *L, void *ctx)
{
    net_presence_event *ev = ctx;
    sh_script_push_handle(L, SH_API_KIND_PEER, ev->gen);
    if (!ev->reason) return 1;
    lua_pushstring(L, ev->reason);
    return 2;
}

void sh_script_net_peer_join(uint64_t key)
{
    net_presence_event ev;
    if (!key || !sh_script_hook_active(SH_SCRIPT_HOOK_PEER_JOIN) || !sh_script_on_owner_thread()) return;
    ev.gen = net_generation(key, NULL);
    ev.reason = NULL;
    if (ev.gen) sh_script_hook_dispatch(SH_SCRIPT_HOOK_PEER_JOIN, push_presence, NULL, &ev);
}

void sh_script_net_peer_leave(uint64_t key, const char *reason)
{
    net_presence_event ev;
    if (!key || !sh_script_on_owner_thread()) return;
    ev.gen = net_generation(key, NULL);
    ev.reason = reason ? reason : "LOBBY_DISCONNECTED_UNKNOWN";
    if (ev.gen) sh_script_hook_dispatch(SH_SCRIPT_HOOK_PEER_LEAVE, push_presence, NULL, &ev);
}

/* Retire a departed connection's work, including the sync cooldown. A second
 * user on the same connection still owns that queue. */
void sh_script_net_left(uint16_t mask)
{
    sh_net_user users[SH_NET_MAX_USERS];
    uint32_t gens[SH_NET_MAX_USERS];
    int n = net_people_read(users, gens);
    if (net_is_client_now()) return;
    for (int i = 0; i < n; i++)
        if ((unsigned)users[i].peer < SH_NET_MAX_PEERS) mask &= ~(1u << users[i].peer);
    if (!mask) return;
    AcquireSRWLockExclusive(&g_net_lock);
    for (int i = 0; i < NET_SYNC_JOBS; i++)
        if (g_sync_jobs[i].used && (mask & (1u << g_sync_jobs[i].peer))) g_sync_jobs[i].used = 0;
    for (int i = 0; i < SH_NET_MAX_PLAYERS; i++)
        if (g_join[i].spawn && (mask & (1u << g_join[i].peer))) g_join[i].spawn = 0;
    for (int peer = 0; peer < SH_NET_MAX_PEERS; peer++) {
        if (!(mask & (1u << peer))) continue;
        tx_clear_locked(peer);
        g_peer_input_mods[peer] = 0;
        memset(&g_rx_rate[peer], 0, sizeof g_rx_rate[peer]);
    }
    ReleaseSRWLockExclusive(&g_net_lock);
}

static int join_peer(void *player)
{
    int peer;
    return net_player_index(player, &peer) ? peer : sh_script_net_player_peer(player);
}

static int push_join_player(lua_State *L, void *player)
{
    sh_script_api_push_engine_entity(L, player);
    return 1;
}

static void notify_player(void *player)
{
    sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_PLAYER_JOIN, player, push_join_player, NULL, player);
}

static void finish_joins(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    for (int i = 0; i < SH_NET_MAX_PLAYERS; i++) {
        uint32_t spawn = g_join[i].spawn;
        int peer = g_join[i].peer;
        void *player;
        if (!spawn || sh_script_net_sync_pending(peer) || sh_script_net_queued_bytes(peer)) continue;
        g_join[i].spawn = 0;
        if (net_is_client_now() || !e || !e->spawn_id) continue;
        player = sh_script_net_slot_player(i);
        if (g_ne && g_ne->peer_unacked && tx_unacked(peer) < 0) continue;
        if (player && e->spawn_id(player) == spawn && join_peer(player) == peer)
            notify_player(player);
    }
}

void sh_script_net_player_join(void *player)
{
    int peer, slot;
    const sh_script_engine *e;
    if (!player || !sh_script_started() || !sh_script_on_owner_thread() || net_is_client_now()) return;
    peer = join_peer(player);
    slot = sh_script_net_slot_of(player);
    if (slot >= 0) g_join[slot].spawn = 0;
    if (peer >= 0 && peer < SH_NET_MAX_PEERS) {
        uint16_t mask = (uint16_t)(1u << (unsigned)peer);
        /* open_net runs for every mod, even those with no on.player_join. The
         * snapshot precedes any delta the join callback may itself write. */
        for (int i = 0; i < g_nsync_wants; i++)
            (void)sh_script_net_sync_vars(g_sync_wants[i].salt, mask);
        e = sh_script_api_engine();
        if (slot >= 0 && e && e->spawn_id &&
            (sh_script_net_sync_pending(peer) || sh_script_net_queued_bytes(peer))) {
            g_join[slot].peer = peer;
            g_join[slot].spawn = e->spawn_id(player);
            return;
        }
    }
    notify_player(player);
}

int sh_script_net_voice(uint64_t key)
{
    return key && g_ne && g_ne->voice_state ? g_ne->voice_state(key) : -1;
}

static int l_net_is_admin(lua_State *L)
{
    lua_pushboolean(L, g_ne && g_ne->is_admin && g_ne->is_admin());
    return 1;
}

/* ---- text chat ---- */

typedef struct net_line {
    uint32_t gen;
    unsigned groups;
    const char *text;
    char edited[SH_NET_CHAT_MAX + 1];
} net_line;

static __declspec(thread) int t_chat_dispatch;

static int push_chat(lua_State *L, void *ctx)
{
    net_line *line = ctx;
    if (line->gen) sh_script_push_handle(L, SH_API_KIND_PEER, line->gen);
    else lua_pushnil(L);
    lua_pushstring(L, line->text);
    /* Each team has one live bit and one dead bit. */
    unsigned teams = (line->groups | (line->groups >> 4)) & 15u;
    lua_pushboolean(L, teams && !(teams & (teams - 1)));
    return 3;
}

static int edit_chat(lua_State *L, int first, int count, void *ctx)
{
    net_line *line = ctx;
    if (!count) return 0;
    if (lua_isboolean(L, first)) return !lua_toboolean(L, first);
    if (lua_type(L, first) == LUA_TSTRING) {
        size_t n;
        const char *text = lua_tolstring(L, first, &n);
        if (!n || n > SH_NET_CHAT_MAX || memchr(text, 0, n)) return 1;
        memcpy(line->edited, text, n + 1);
        line->text = line->edited;
    }
    return 0;
}

static int filter_line(net_line *line)
{
    int blocked;
    if (net_is_client_now() || !sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_CHAT)) return 0;
    t_chat_dispatch++;
    blocked = sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_CHAT, push_chat, edit_chat, line);
    t_chat_dispatch--;
    return blocked;
}

void sh_script_net_chat(uint64_t key, const char *text, unsigned groups)
{
    net_line line;
    if (!text || !sh_script_hook_active(SH_SCRIPT_HOOK_CHAT) || !sh_script_on_owner_thread()) return;
    line.gen = net_generation(key, NULL);
    line.groups = groups;
    line.text = text;
    t_chat_dispatch++;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_CHAT, push_chat, NULL, &line);
    t_chat_dispatch--;
}

/* QueueReliableClientGameMsg has not deserialized the object yet. Read the
 * same u32 + byte lobby ID, byte-aligned group byte and NUL string without
 * changing the caller's reader. The original owns decoding and relay. */
int sh_script_net_filter_chat(int type, int sender, const sh_net_bitmsg *wire,
                              uint8_t replacement[SH_NET_CHAT_MAX + 7])
{
    sh_net_bitreader br;
    net_line line;
    uint32_t lo, hi;
    int peer = -1;
    size_t len;
    if (type != SH_NET_MSG_CHAT || !wire || !wire->read_data || wire->overflowed ||
        wire->read_count < 0 || wire->read_count >= wire->cur_size || wire->read_bit < 0 ||
        wire->read_bit > 7 || wire->cur_size > SH_NET_ENGINE_MAX_MSG ||
        !sh_script_on_owner_thread() || !sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_CHAT) ||
        net_is_client_now()) return 0;
    sh_net_br_init(&br, wire->read_data, (size_t)wire->cur_size);
    br.byte_pos = (size_t)wire->read_count;
    br.bit_pos = wire->read_bit;
    if (!sh_net_br_read_bits(&br, 32, &lo) || !sh_net_br_read_bits(&br, 8, &hi)) return 0;
    if (br.bit_pos) br.byte_pos++;
    if (br.byte_pos >= br.size) return 0;
    line.groups = br.buf[br.byte_pos++];
    line.text = (const char *)br.buf + br.byte_pos;
    if (!memchr(line.text, 0, br.size - br.byte_pos)) return 0;
    line.gen = net_generation(lo | ((uint64_t)hi << 32), &peer);
    if (!line.gen || sender < 0 || peer != sender || filter_line(&line)) return -1;
    if (line.text != line.edited) return 0;
    memcpy(replacement, &lo, sizeof lo);
    replacement[4] = (uint8_t)hi;
    replacement[5] = (uint8_t)line.groups;
    len = strlen(line.text) + 1;
    memcpy(replacement + 6, line.text, len);
    return (int)len + 6;
}

static const char *chat_string(lua_State *L, int index, const char *call, int empty_ok)
{
    size_t len = 0;
    const char *s = lua_type(L, index) == LUA_TSTRING ? lua_tolstring(L, index, &len) : NULL;
    if (!s || (!empty_ok && !len) || len > SH_NET_CHAT_MAX || memchr(s, 0, len))
        sh_script_refuse(L, "\"%s\" needs %sstring of at most %d bytes without a zero byte",
                         call, empty_ok ? "a " : "a nonempty ", SH_NET_CHAT_MAX);
    return s;
}

static int l_net_say(lua_State *L)
{
    net_line line;
    uint64_t key = 0;
    int slot;
    line.text = chat_string(L, 1, "net.say", 0);
    if (!lua_isnoneornil(L, 2) && !lua_isboolean(L, 2))
        sh_script_refuse(L, "\"net.say\" team_only must be a boolean");
    if (t_chat_dispatch || !g_ne || !g_ne->say || !g_ne->chat_groups) {
        lua_pushboolean(L, 0);
        return 1;
    }
    slot = sh_script_net_slot_of(sh_script_api_local_player());
    (void)sh_script_net_slot_key(slot, &key);
    line.gen = net_generation(key, NULL);
    /* Without a lobby user, SendChatText has no speaker ID. Keep an
     * isolated solo line on this HUD and deliver the same local event. */
    if (!key && line.gen && !net_remote_peers()) {
        line.groups = 0xFFu;
        int sent = !lua_toboolean(L, 2) && g_ne->print_chat && !filter_line(&line) &&
                   g_ne->print_chat(line.text, "");
        if (sent) sh_script_net_chat(0, line.text, line.groups);
        lua_pushboolean(L, sent);
    } else {
        line.groups = g_ne->chat_groups(lua_toboolean(L, 2));
        lua_pushboolean(L, line.groups && !filter_line(&line) && g_ne->say(line.text, line.groups));
    }
    return 1;
}

static int l_net_print_chat(lua_State *L)
{
    const char *text = chat_string(L, 1, "net.print_chat", 0);
    const char *speaker = "";
    if (!lua_isnoneornil(L, 2)) {
        if (!lua_istable(L, 2)) sh_script_refuse(L, "\"net.print_chat\" opts must be a table");
        lua_getfield(L, 2, "speaker");
        if (!lua_isnil(L, -1)) speaker = chat_string(L, -1, "net.print_chat speaker", 1);
    }
    lua_pushboolean(L, g_ne && g_ne->print_chat && g_ne->print_chat(text, speaker));
    return 1;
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
    /* The player's slot names its lobby user, whose peer index is the same number on every machine. */
    if (net_player_index(ent, &peer)) {
        lua_pushinteger(L, (lua_Integer)peer);
        return 1;
    }
    if (!g_ne || !g_ne->player_target || !g_ne->player_target(ent, &mask, &is_local, &peer)) {
        lua_pushnil(L);
        return 1;
    }
    if (is_local) {
        int lp = (g_ne && g_ne->local_peer) ? g_ne->local_peer() : -1;
        lua_pushinteger(L, (lua_Integer)lp);
        return 1;
    }
    /* Without the slot table a remote player's number is known on the host only (its peer mask). */
    if (peer < 0 || net_is_client_now()) {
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

/* idClientGameMsg_PlayAISound writes a managed spawn id, a sound resource id
 * and a six-bit soundChannel_t. The target is argument one of the audio call. */
int sh_script_net_play_ai_sound(lua_State *L, uint32_t spawn, uint32_t resource, unsigned channel)
{
    uint16_t mask;
    int local;
    uint8_t payload[8];
    sh_net_bitwriter bw;
    if (!SH_NET_IS_NETWORKED(spawn) ||
        !resource || channel >= 40 || !parse_target(L, 1, "audio.play_ai_sound", &mask, &local)) return 0;
    sh_net_bw_init(&bw, payload, sizeof payload);
    return sh_net_bw_write_bits(&bw, spawn, 24) && sh_net_bw_write_bits(&bw, resource, 32) &&
           sh_net_bw_write_bits(&bw, channel, 6) &&
           net_send_verified(SH_NET_MSG_PLAY_AI_SOUND, payload, sh_net_bw_size(&bw), local, mask);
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
    lua_pushboolean(L, 1);
    return 1;
}

static int l_net_send(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *channel;
    uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t pkt_len = 0;
    char err[160] = { 0 };
    int is_client = net_is_client_now();
    int to_host = 0, also_local = 0, top = lua_gettop(L), count;
    uint16_t mask = 0;
    int ok = 1;

    if (is_client) {
        /* A client sends to the host (nil, "host", -1 or the host's peer), or to itself ("local"). */
        int t = lua_type(L, 1);
        if (t == LUA_TNONE || t == LUA_TNIL) {
            to_host = 1;
        } else if (t == LUA_TSTRING) {
            const char *s = lua_tostring(L, 1);
            if (!strcmp(s, "host") || !strcmp(s, "server")) to_host = 1;
            else if (!strcmp(s, "local")) also_local = 1;
            else sh_script_refuse(L, "\"net.send\" on a client sends to the host (nil, \"host\" or -1) or to \"local\"");
        } else if (t == LUA_TNUMBER) {
            int is_int = 0;
            lua_Integer p = lua_tointegerx(L, 1, &is_int);
            if (is_int && p == -1) to_host = 1;
            else sh_script_refuse(L, "\"net.send\" on a client sends to the host (nil, \"host\" or -1) or to \"local\"");
        } else if (sh_script_net_is_peer(L, 1, NULL)) {
            sh_net_user u;
            if (!sh_script_net_check_peer(L, 1, "net.send", &u)) {
                lua_pushboolean(L, 0);
                return 1;
            }
            if (u.peer == -1) to_host = 1;
            else sh_script_refuse(L, "\"net.send\" on a client sends to the host; this peer is another client");
        } else {
            sh_script_refuse(L, "\"net.send\" on a client sends to the host (nil, \"host\" or -1) or to \"local\"");
        }
    } else {
        int t = lua_type(L, 1);
        if (t == LUA_TNONE || t == LUA_TNIL) {
            /* On the host nil is every remote peer. */
            mask = 0xFFFFu;
            also_local = 0;
        } else if (!parse_target(L, 1, "net.send", &mask, &also_local)) {
            lua_pushboolean(L, 0);
            return 1;
        }
    }

    channel = check_channel_arg(L, 2, "net.send", "channel");
    count = top > 2 ? top - 2 : 0;
    if (count > SH_NET_MAX_ARGS)
        sh_script_refuse(L, "\"net.send\" sends at most %d values, got %d", SH_NET_MAX_ARGS, count);
    /* One value (or none) is a MSG frame, for one payload; several are a CALL frame. */
    if (!net_encode_frame(L, 3, count, count >= 2 ? SH_NET_SUBOP_CALL : SH_NET_SUBOP_MSG, salt, channel, 0,
                          pkt, sizeof pkt, &pkt_len, err, sizeof err))
        sh_script_refuse(L, "\"net.send\" %s", err[0] ? err : "could not encode payload");

    net_ensure_recv_hook();

    if (to_host || mask != 0) {
        ok = net_send_custom_wire(pkt, pkt_len, to_host, mask);
        if (!ok) {
            lua_pushboolean(L, 0);
            return 1;
        }
    }
    if (also_local) net_dispatch_local(pkt, pkt_len);
    lua_pushboolean(L, ok);
    return 1;
}

/* net.on's options: args (a list of up to 16 type names, each with "?" to take nil too) and from. */
static void net_on_opts(lua_State *L, int idx, int *from, int *nargs, uint8_t *args)
{
    if (lua_type(L, idx) != LUA_TTABLE)
        sh_script_refuse(L, "\"net.on\" options are a table, got %s", luaL_typename(L, idx));
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        const char *k;
        if (lua_type(L, -2) != LUA_TSTRING)
            sh_script_refuse(L, "\"net.on\" options are named: args and from");
        k = lua_tostring(L, -2);
        if (!strcmp(k, "from")) {
            const char *v = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
            if (v && !strcmp(v, "any")) *from = NET_FROM_ANY;
            else if (v && !strcmp(v, "host")) *from = NET_FROM_HOST;
            else if (v && !strcmp(v, "client")) *from = NET_FROM_CLIENT;
            else sh_script_refuse(L, "\"net.on\" from is \"host\", \"client\" or \"any\"");
        } else if (!strcmp(k, "args")) {
            lua_Integer n, i;
            if (lua_type(L, -1) != LUA_TTABLE)
                sh_script_refuse(L, "\"net.on\" args is a list of type names, got %s", luaL_typename(L, -1));
            n = (lua_Integer)lua_rawlen(L, -1);
            if (n > SH_NET_MAX_ARGS) sh_script_refuse(L, "\"net.on\" args lists at most %d types", SH_NET_MAX_ARGS);
            for (i = 1; i <= n; i++) {
                size_t len = 0;
                const char *s;
                char name[16];
                int t, opt = 0;
                lua_rawgeti(L, -1, i);
                s = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &len) : NULL;
                if (s && len > 1 && s[len - 1] == '?') { opt = 1; len--; }
                if (s && len < sizeof name) { memcpy(name, s, len); name[len] = '\0'; }
                else name[0] = '\0';
                for (t = NET_ARG_ANY; t <= NET_ARG_PLAYER && strcmp(name, k_net_arg_names[t]) != 0; t++) {}
                if (t > NET_ARG_PLAYER)
                    sh_script_refuse(L, "\"net.on\" args[%d] is not a type: any, nil, boolean, number, integer, string, "
                                        "vec3, table, entity or player, each with ? to take nil too", (int)i);
                args[i - 1] = (uint8_t)(t | (opt ? NET_ARG_OPTIONAL : 0));
                lua_pop(L, 1);
            }
            *nargs = (int)n;
        } else {
            sh_script_refuse(L, "\"net.on\" has no option \"%s\"; it takes args and from", k);
        }
        lua_pop(L, 1);
    }
}

static int net_push_hook(lua_State *L, uint32_t id)
{
    net_hook_ud *u;
    if (!id) return luaL_error(L, "not enough memory");
    u = (net_hook_ud *)lua_newuserdatauv(L, sizeof *u, 0);
    u->id = id;
    luaL_setmetatable(L, SHS_MT_NET_HOOK);
    return 1;
}

static int l_net_on(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *channel = check_channel_arg(L, 1, "net.on", "channel");
    int from = NET_FROM_ANY, nargs = -1;
    uint8_t args[SH_NET_MAX_ARGS];
    if (lua_type(L, 2) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"net.on\" needs a handler function as its second value, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    memset(args, 0, sizeof args);
    if (!lua_isnoneornil(L, 3)) net_on_opts(L, 3, &from, &nargs, args);
    net_ensure_recv_hook();
    return net_push_hook(L, listener_add(L, NET_LISTEN_MSG, salt, channel, 0, from, nargs, args, 2));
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
    dispatch_listeners(NET_LISTEN_VAR, -1, 1, hdr.salt, hdr.channel, 0, pkt + hdr.payload_off,
                       pkt_len - hdr.payload_off, 1);
    lua_pushboolean(L, 1);
    return 1;
}

/* net.var reads a map variable. */
static int l_net_map_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key = check_channel_arg(L, 1, "net.var", "key");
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
    if (lua_type(L, 2) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"net.on_var\" needs a handler function as its second value, got %s",
                         lua_isnoneornil(L, 2) ? "nothing" : luaL_typename(L, 2));
    net_ensure_recv_hook();
    return net_push_hook(L, listener_add(L, NET_LISTEN_VAR, salt, key, 0, NET_FROM_ANY, -1, NULL, 2));
}

static void net_limit(lua_State *L, const char *name, lua_Integer v)
{
    lua_pushinteger(L, v);
    lua_setfield(L, -2, name);
}

static int l_net_limits(lua_State *L)
{
    lua_createtable(L, 0, 14);
    net_limit(L, "packet", SH_NET_CUSTOM_MAX_PACKET);
    net_limit(L, "values", SH_NET_MAX_ARGS);
    net_limit(L, "string", SH_NET_MAX_STRING_LEN);
    net_limit(L, "table_depth", SH_NET_MAX_TABLE_DEPTH);
    net_limit(L, "table_entries", SH_NET_MAX_TABLE_ENTRIES);
    net_limit(L, "name", SH_NET_MAX_CHANNEL_LEN);
    net_limit(L, "unacked", SH_NET_UNACKED_LIMIT);
    net_limit(L, "engine_queue", SH_NET_ENGINE_MAX_MSG);
    net_limit(L, "held", SH_NET_TX_QUEUE_BYTES);
    net_limit(L, "receive", SH_NET_RX_BUDGET_BYTES);
    net_limit(L, "peers", SH_NET_MAX_PEERS);
    net_limit(L, "players", SH_NET_MAX_PLAYERS);
    net_limit(L, "map_vars", NET_MAX_VARS);
    net_limit(L, "entity_vars", SH_NET_MAX_ENT_VARS);
    return 1;
}

/* The net id of the entity at `idx` (and its spawn id), refusing one that is not networked: 0 when it is gone. */
static int net_check_networked(lua_State *L, int idx, const char *call, uint32_t *id, uint32_t *full)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ent = sh_script_api_entity(L, idx, call, NULL);
    uint32_t sid;
    if (!ent || !e || !e->spawn_id) return 0;
    sid = e->spawn_id(ent);
    if (sid == SH_SCRIPT_SPAWN_ID_NONE) return 0;
    if (!SH_NET_IS_NETWORKED(sid))
        sh_script_refuse(L, "\"%s\" needs a networked entity; this one exists on this machine only", call);
    *id = sid & SH_NET_ID_MASK;
    *full = sid;
    return 1;
}

static int l_set_net_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key;
    uint8_t pkt[SH_NET_CUSTOM_MAX_PACKET];
    size_t pkt_len = 0, off;
    char err[160] = { 0 };
    sh_net_custom_hdr hdr;
    uint32_t id = 0, full = 0;
    int mp;
    if (!net_check_networked(L, 1, "set_net_var", &id, &full)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    key = check_channel_arg(L, 2, "set_net_var", "key");
    if (net_is_client_now()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!net_encode_frame(L, 3, 1, SH_NET_SUBOP_ENT_SET, salt, key, id, pkt, sizeof pkt, &pkt_len, err, sizeof err))
        sh_script_refuse(L, "\"set_net_var\" %s", err[0] ? err : "could not encode value");
    if (!sh_net_custom_parse_header(pkt, pkt_len, &hdr)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    off = hdr.payload_off + 4u;
    if (!evar_room(hdr.salt, id, key)) {
        lua_pushboolean(L, 0);
        lua_pushfstring(L, "the map holds %d entity net vars already", SH_NET_MAX_ENT_VARS);
        return 2;
    }
    net_ensure_recv_hook();
    mp = (g_ne && g_ne->is_multiplayer && g_ne->is_multiplayer()) ? 1 : 0;
    if (mp && !net_send_custom_wire(pkt, pkt_len, 0, 0xFFFFu)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!evar_set(hdr.salt, id, full, key, pkt + off, pkt_len - off)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "not enough memory");
        return 2;
    }
    dispatch_listeners(NET_LISTEN_ENT, -1, 1, hdr.salt, key, id, pkt + off, pkt_len - off, 1);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_net_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key;
    uint8_t val[SH_NET_CUSTOM_MAX_PACKET];
    size_t val_len = 0;
    uint32_t id = 0, full = 0;
    net_buf_r r;
    if (!net_check_networked(L, 1, "net_var", &id, &full)) {
        lua_pushnil(L);
        return 1;
    }
    key = check_channel_arg(L, 2, "net_var", "key");
    net_ensure_recv_hook();
    if (!evar_get(salt, id, key, val, sizeof val, &val_len)) {
        lua_pushnil(L);
        return 1;
    }
    r.buf = val;
    r.len = val_len;
    r.pos = 0;
    r.err = 0;
    if (!decode_lua_val(L, &r, 0) || r.err || r.pos != r.len) lua_pushnil(L);
    return 1;
}

static int l_on_net_var(lua_State *L)
{
    const char *salt = sh_script_salt(L);
    const char *key;
    uint32_t id = 0, full = 0;
    if (!net_check_networked(L, 1, "on.net_var", &id, &full)) {
        lua_pushnil(L);
        return 1;
    }
    key = check_channel_arg(L, 2, "on.net_var", "key");
    if (lua_type(L, 3) != LUA_TFUNCTION)
        sh_script_refuse(L, "\"on.net_var\" needs a handler function as its third value, got %s",
                         lua_isnoneornil(L, 3) ? "nothing" : luaL_typename(L, 3));
    net_ensure_recv_hook();
    return net_push_hook(L, listener_add(L, NET_LISTEN_ENT, salt, key, id, NET_FROM_ANY, -1, NULL, 3));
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

    /* The host pushes this mod on join. A client also requests it when its scripts are ready. */
    net_sync_want_add(sh_script_salt(L));
#ifndef SH_SCRIPT_PURE
    sh_net_hooks_open();
#endif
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
static void                  **g_common_slot;

void **sh_script_net_session_slot(void) { return g_session_slot; }

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

void *sh_net_acting_lobby(void)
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
    if (!g_fn_game_is_server) return 1;
    __try {
        void *game = sh_entity_gamemgr();
        if (game) host = g_fn_game_is_server(game) != 0 ? 1 : 0;
    } __except (av_only(GetExceptionCode())) {
        host = 1;
    }
    return host;
}

static int eng_is_multiplayer(void)
{
    void *lobby = sh_net_acting_lobby();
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
    void *lobby = sh_net_acting_lobby();
    int remote = eng_connected_remote_peers(lobby);
    return 1 + remote;
}

/* This machine's peer index on the host: -1 on the host (idLobby vtable +0x8, IsHost) and with no lobby; a client's
 * idLobby +0x1E94, written from the host's hello ack (idLobby::HandleHelloAck, VK 0x1418010D0 / GL 0x141801CD0). */
static int eng_local_peer(void)
{
    void *lobby = sh_net_acting_lobby();
    int peer = -1;
    if (!lobby) return -1;
    __try {
        void **vt = *(void ***)lobby;
        if (vt && !((net_lobby_bool_fn)vt[NET_LOBBY_IS_HOST_VOFF / sizeof(void *)])(lobby))
            peer = *(const int *)((const uint8_t *)lobby + SH_NET_LOBBY_PEER_ON_HOST_OFF);
    } __except (av_only(GetExceptionCode())) {
        peer = -1;
    }
    return (peer >= 0 && peer < SH_NET_MAX_PEERS) ? peer : -1;
}

/* The acting lobby's users (idLobby +0x4E20 lobbyUser_t*, count +0x4E28; the list is compacted when a user leaves,
 * idLobby::RemoveUsersWithDisconnectedPeers VK 0x141985920 / GL 0x141979FF0), those with a lobbyUserID. */
static int eng_users(sh_net_user *out, int cap)
{
    void *lobby = sh_net_acting_lobby();
    int n = 0;
    if (!lobby || !out || cap <= 0) return 0;
    __try {
        const uint8_t *lb = (const uint8_t *)lobby;
        const uint8_t *const *list = *(const uint8_t *const *const *)(lb + SH_NET_LOBBY_USERS_OFF);
        int count = *(const int *)(lb + SH_NET_LOBBY_USER_COUNT_OFF), i;
        if (!list || count <= 0 || count > 64) return 0;
        for (i = 0; i < count && n < cap; i++) {
            const uint8_t *u = list[i];
            uint32_t lo;
            uint8_t hi;
            size_t k;
            if (!u) continue;
            lo = *(const uint32_t *)(u + SH_NET_USER_ID_OFF);
            hi = *(const uint8_t *)(u + SH_NET_USER_ID_HI_OFF);
            if (lo == 0 || hi == 0xFFu) continue;
            if (hi == 1 && u[0x21]) continue; /* pending dedicated-lobby removal */
            out[n].team = *(const int *)(u + SH_NET_USER_TEAM_OFF);
            out[n].ping = *(const int *)(u + SH_NET_USER_PING_OFF);
            out[n].key = (uint64_t)lo | ((uint64_t)hi << 32);
            out[n].peer = *(const int *)(u + SH_NET_USER_PEER_OFF);
            for (k = 0; k < SH_NET_NAME_MAX; k++) {
                char c = (char)u[SH_NET_USER_NAME_OFF + k];
                if (!c) break;
                out[n].name[k] = ((unsigned char)c < 0x20u || c == 0x7F) ? '?' : c;
            }
            out[n].name[k] = '\0';
            n++;
        }
    } __except (av_only(GetExceptionCode())) {
        n = 0;
    }
    return n;
}

/* The lobbyUserID of a player slot: idGameLocal +0x49D494 + slot * 8, a u32 then a u8 (0 / 0xFF is none), written by
 * SetupPlayer (VK 0x1403B6BC0 / GL 0x1403B62E0) and read by VK 0x140392E60 / GL 0x140392730. */
static int eng_slot_user(int slot, uint64_t *key)
{
    const uint8_t *gm = (const uint8_t *)sh_entity_gamemgr();
    uint32_t lo = 0;
    uint8_t hi = 0xFFu;
    if (!gm || !key || slot < 0 || slot >= SH_NET_MAX_PLAYERS) return 0;
    __try {
        lo = *(const uint32_t *)(gm + SH_NET_GAME_SLOT_USERS_OFF + (size_t)slot * 8u);
        hi = *(const uint8_t *)(gm + SH_NET_GAME_SLOT_USERS_OFF + (size_t)slot * 8u + 4u);
    } __except (av_only(GetExceptionCode())) {
        return 0;
    }
    if (lo == 0 || hi == 0xFFu) return 0;
    *key = (uint64_t)lo | ((uint64_t)hi << 32);
    return 1;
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

    lobby = sh_net_acting_lobby();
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
    return sh_script_net_lobby_peer_unacked(sh_net_acting_lobby(), peer);
}

/* The acting lobby's host peer index; -1 on the host itself (idLobby vtable +0x8, IsHost: HandleConnectionRequest
 * refuses "since not a host" on it). */
static int eng_host_peer(void)
{
    void *lobby = sh_net_acting_lobby();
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
    lobby = sh_net_acting_lobby();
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
    eng_peer_unacked,
    eng_users,
    eng_slot_user,
    sh_net_native_admin,
    sh_net_native_voice,
    sh_net_native_groups,
    sh_net_native_say,
    sh_net_native_print,
    sh_script_camera_local, 1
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
        sh_sig_resolve_id(module_base, SH_SIG_StartSteamVoiceCapture, &r) != SIG_OK)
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
        sh_sig_resolve_id(module_base, SH_SIG_NetLobbyQueueReliable, &r) == SIG_OK)
        g_fn_queue_reliable = (net_queue_reliable_fn)r.addr;
    if (!g_target_handle_reliable &&
        sh_sig_resolve_id(module_base, SH_SIG_NetLobbyHandleReliable, &r) == SIG_OK) {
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
    if (sh_sig_resolve_id(module_base, SH_SIG_NetLobbySendToPeers, &r) == SIG_OK) {
        g_fn_send_to_peers = (net_send_to_peers_fn)r.addr;
        g_common_slot = decode_rip_slot((const uint8_t *)r.addr + SH_NET_SENDPEERS_COMMON_OFF);
        ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_NetPlayerPeerMask, &r) == SIG_OK) {
        g_fn_player_peer_mask = (net_player_peer_mask_fn)r.addr;
        g_session_slot = decode_rip_slot((const uint8_t *)r.addr + SH_NET_PEERMASK_SESSION_OFF);
        ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_NetGameIsServer, &r) == SIG_OK) {
        g_fn_game_is_server = (net_game_is_server_fn)r.addr;
        ok++;
    }
    if (net_resolve_lobby_transport(module_base)) custom_ok = 2;
    if (!g_common_slot) {
        g_common_slot = (void **)glb_resolve(module_base, "validator_manager", NULL);
    }

    sh_net_hooks_install(module_base, g_session_slot);
    sh_script_net_set_engine(&k_net_engine);
    sh_script_net_register();
    sh_script_net_peer_register();
    /* A mod's saved data (store.mod, store.map, store.player) installs with the session's services. */
    (void)sh_script_store_install();
    if (ok >= 3 && g_session_slot && sh_entity_game_bound() && g_common_slot) {
        backend_log(custom_ok >= 2
            ? "SCRIPTS: co-op reliable transport resolved (stock 0x18/0x7D-0x85 + custom 0x32 recv)"
            : "SCRIPTS: host co-op reliable presentation transport (0x18, 0x7D-0x85) resolved");
        return 1;
    }
    backend_log("SCRIPTS: host co-op transport partially resolved; solo-only fallback active");
    return 0;
}

#endif /* SH_SCRIPT_PURE */
