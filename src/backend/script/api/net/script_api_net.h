/* script_api_net.h -- Host-driven stock SnapMap co-op presentation messages
 * (opcodes 0x18 and 0x7D-0x85) and session/peer inspection (Phase 2 Lane M1);
 * mod-scoped messages (typed, directed channels), replicated map variables and
 * entity net vars over wire byte 0x32, with the late joiner's state; the
 * session's people (peer handles) and player slots.
 *
 * All wire layouts are statically verified on DOOM 2016 build 13954591 (VK & GL)
 * against idClientGameMsg_*::Serialize and idBitMsg::WriteBits/ReadBits/WriteString.
 * Pure half (bit-packing, encoders, target routing, rate limiter, Lua bindings)
 * builds standalone under SH_SCRIPT_PURE. */
#ifndef SH_SCRIPT_API_NET_H
#define SH_SCRIPT_API_NET_H

#include <stddef.h>
#include <stdint.h>
#include "../../../signatures.h"
#include "../../script_handles.h"
#include "../../weapon_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

/* Vanilla-safe custom Snapmap+ wire byte inside idLobby::HandleReliableMsg
 * (VK 0x141803B20 / GL 0x141804720): stock peers silently ignore 0x32 with zero drop/crash. */
#define SH_NET_WIRE_CUSTOM           0x32u
#define SH_NET_CUSTOM_MAGIC_0        0x53u  /* 'S' */
#define SH_NET_CUSTOM_MAGIC_1        0x48u  /* 'H' */
#define SH_NET_CUSTOM_VERSION        1u

#define SH_NET_SUBOP_MSG             0x01u  /* net.send with one value -> net.on */
#define SH_NET_SUBOP_VAR_SET         0x02u  /* net.set_var -> cache + net.on_var */
#define SH_NET_SUBOP_VAR_SYNC        0x03u  /* host -> peer replicated var sync batch */
#define SH_NET_SUBOP_ENT_SET         0x04u  /* host -> peers: one entity net var (key, u32 net id, value; nil clears) */
#define SH_NET_SUBOP_ENT_SYNC        0x05u  /* host -> peer: entity net var batch (count, then net id, key, value) */
#define SH_NET_SUBOP_ENT_CLEAR       0x06u  /* host -> peers: an entity was removed; its net vars are gone (u32 net id) */
#define SH_NET_SUBOP_CALL            0x07u  /* net.send with several values -> net.on (channel, count, values) */
#define SH_NET_SUBOP_SYNC_REQ        0x08u  /* client -> host: send this mod's replicated state (no body) */
/* Scope 0 (salt length 0) is the product's own: control frames no mod can send or receive. */
#define SH_NET_SUBOP_PRODUCT         0x10u
#define SH_NET_PRODUCT_MAX_BODY      32u
#define SH_NET_SUBOP_INPUT_MODS      0x11u  /* scope 0 client -> host physical modifier key bitmask (6 bytes) */
#define SH_NET_SUBOP_MAGAZINE        0x12u  /* scope 0 reload event or host inventory result */
#define SH_NET_SUBOP_HUD             0x14u  /* scope 0 host HUD or join snapshot request */
#define SH_NET_SUBOP_BATCH           0x15u  /* scope 0: little-endian u16 length + complete frame, repeated */
#define SH_NET_SUBOP_SKIN            0x13u  /* scope 0 host skin or join snapshot request */

#define SH_NET_MOD_LSHIFT            0x01u
#define SH_NET_MOD_RSHIFT            0x02u
#define SH_NET_MOD_LCTRL             0x04u
#define SH_NET_MOD_RCTRL             0x08u
#define SH_NET_MOD_LALT              0x10u
#define SH_NET_MOD_RALT              0x20u
#define SH_NET_MOD_SHIFT             (SH_NET_MOD_LSHIFT | SH_NET_MOD_RSHIFT)
#define SH_NET_MOD_CTRL              (SH_NET_MOD_LCTRL  | SH_NET_MOD_RCTRL)
#define SH_NET_MOD_ALT               (SH_NET_MOD_LALT   | SH_NET_MOD_RALT)
#define SH_NET_MOD_ALL               0x3Fu

#define SH_NET_MAX_CHANNEL_LEN       64u    /* channel / var key max length */
#define SH_NET_MAX_SALT_LEN          16u    /* mod salt scope max length */
#define SH_NET_MAX_STRING_LEN        512u   /* payload string max length */
#define SH_NET_MAX_TABLE_DEPTH       4      /* max nested table depth */
#define SH_NET_MAX_TABLE_ENTRIES     128    /* safety cap per table */
#define SH_NET_CUSTOM_MAX_PACKET     1024u  /* strict <= 1024 byte total packet cap */
#define SH_NET_MAX_PEERS             16
#define SH_NET_MAX_PLAYERS           12     /* player slots, entity numbers 0..11 */
#define SH_NET_MAX_ARGS              16     /* values in one net.send, types in one net.on args list */
#define SH_NET_MAX_GLOBAL_VARS       512    /* replicated map variables held across mods */
#define SH_NET_MAX_ENT_VARS          1024   /* entity net vars held at once, every mod together */
#define SH_NET_MAX_USERS             32     /* lobby users read at once */
#define SH_NET_NAME_MAX              64     /* a person's name, bytes */

/* Only ids that survive the managed-pointer round trip can be exported. */
#define SH_NET_ID_MASK               0x00FFFFFFu
#define SH_NET_ID_NETWORKED          0x01000000u
#define SH_NET_IS_NETWORKED(spawn_id) sh_script_networked(spawn_id)

static inline int sh_net_valid_id(uint32_t low)
{
    return low <= SH_NET_ID_MASK && sh_script_networked(low | SH_NET_ID_NETWORKED);
}

enum sh_net_val_tag {
    SH_NET_TAG_NIL    = 0x00,
    SH_NET_TAG_FALSE  = 0x01,
    SH_NET_TAG_TRUE   = 0x02,
    SH_NET_TAG_NUMBER = 0x03, /* IEEE-754 little-endian double (8 bytes) */
    SH_NET_TAG_STRING = 0x04, /* u16 LE length (0..512) + UTF-8/ASCII bytes */
    SH_NET_TAG_VEC3   = 0x05, /* 3 x IEEE-754 little-endian float (12 bytes) */
    SH_NET_TAG_TABLE  = 0x06, /* u16 LE count (0..128) + count * (key, val) */
    SH_NET_TAG_INT    = 0x07, /* 64-bit signed little-endian integer (8 bytes) */
    SH_NET_TAG_ENTITY = 0x08  /* u32 LE net id (low 24 bits of a networked spawn id); nil where it does not exist */
};

/* One person in the session: a user of the acting idLobby (+0x4E20 the lobbyUser_t* list, +0x4E28 its count).
 * key is the lobbyUserID (user +0x14 u32 | user +0x18 u8 << 32); peer is the user's peerIndexOnHost (user +0x10, -1
 * for the host's own people), the same number on every machine (idLobby::RemoveUsersWithDisconnectedPeers dumps it as
 * "peerIndexOnHost", VK 0x141985920 / GL 0x141979FF0); name is user +0x681. Key 0 is the local person of a session
 * without lobby users (solo play). */
typedef struct sh_net_user {
    uint64_t key;
    int      peer;
    int      team;
    int      ping;
    char     name[SH_NET_NAME_MAX + 1];
} sh_net_user;

/* A peer handle is a handle of kind SH_API_KIND_PEER (sh_script_push_handle) whose key is the presence generation
 * it was made in: every arrival of a person gets a new one, never reused in the process, so a person who leaves and
 * comes back is a new presence and an old handle stays stale (R-architecture 3.2, corrected 2026-12-10). */

/* Stock SnapMap reliable game message IDs (wire type = game_id + SH_NET_WIRE_BASE). */
#define SH_NET_WIRE_BASE             0x33u
#define SH_NET_MSG_CHAT              0x11  /* idClientGameMsg_BroadcastTextChat */
#define SH_NET_CHAT_MAX              256   /* SendChatText caps the idStr at 0x100 bytes */
#define SH_NET_MSG_HIDE_SHOW         0x18  /* idClientGameMsg_UpdateSnapClientHideShow */
#define SH_NET_MSG_SNAP_MESSAGE      0x7D  /* idClientGameMsg_SendSnapMessage */
#define SH_NET_MSG_TRANSMISSION      0x7E  /* idClientGameMsg_SendSnapTransmissionMessage */
#define SH_NET_MSG_CODEX             0x7F  /* idClientGameMsg_SendSnapCodexMessage */
#define SH_NET_MSG_PLAY_AI_SOUND     0x63
#define SH_NET_MSG_PLAY_SOUND        0x80  /* idClientGameMsg_PlaySnapSound */
#define SH_NET_MSG_STOP_SOUND        0x81  /* idClientGameMsg_StopSnapSound */
#define SH_NET_MSG_PLAY_MUSIC        0x82  /* idClientGameMsg_PlaySnapMusic */
#define SH_NET_MSG_STOP_MUSIC        0x83  /* idClientGameMsg_StopSnapMusic */
#define SH_NET_MSG_ACTIVATE_CAMERA   0x84  /* idClientGameMsg_ActivateSnapCamera */
#define SH_NET_MSG_DEACTIVATE_CAMERA 0x85  /* idClientGameMsg_DeactivateSnapCamera */

/* Safety bounds keeping every send well below the 8000-byte per-peer drop cliff
 * (idReliableQueue::Append VK 0x141976960 / GL 0x14196B2F0). */
#define SH_NET_MAX_PAYLOAD           1024u
#define SH_NET_MAX_TEXT_LEN          512u
#define SH_NET_MAX_HIDE_SHOW_IDS     128
#define SH_NET_ENGINE_MAX_MSG        8000

/* Send-side backpressure. idLobby::QueueReliableMessage (VK 0x1418093E0 / GL 0x14180A070) drops a peer when its
 * reliable queue cannot take a message: idReliableQueue::Append refuses when queued bytes + 1 + length reach 8000.
 * A send waits in a local queue while the peer's queued (unacknowledged) bytes plus its own wire cost exceed half of
 * that, and leaves as acknowledgements free the engine's queue. */
#define SH_NET_PACKET_LIMIT          8      /* keep slots for native traffic before its 15-message warning */
#define SH_NET_UNACKED_LIMIT         4000u
#define SH_NET_TX_QUEUE_BYTES        16384u /* most bytes held locally per target; a send past it is refused */
/* The engine's counters, identical on both renderers: peer record +0x240 is the peer's reliable channel; channel
 * +0x1F58 is its outgoing idReliableQueue (count +0x8, capacity +0xC, queued bytes +0x310). */
#define SH_NET_PEER_CHANNEL_OFF      0x240u
#define SH_NET_CHANNEL_QUEUED_BYTES  0x2268u  /* 0x1F58 + 0x310 */
#define SH_NET_CHANNEL_QUEUED_COUNT  0x1F60u  /* 0x1F58 + 0x8 */
#define SH_NET_CHANNEL_QUEUE_CAP     0x1F64u  /* 0x1F58 + 0xC */

/* Receive-side cap: 0x32 bytes accepted per sending peer per window; frames past it are dropped. */
#define SH_NET_RX_BUDGET_BYTES       16384u
#define SH_NET_RX_WINDOW_MS          1000u

/* Verified 48-byte DOOM 2016 idBitMsg layout (build 13954591, VK & GL). */
typedef struct sh_net_bitmsg {
    uint8_t       *write_data;     /* +0x00 */
    const uint8_t *read_data;      /* +0x08 */
    int32_t        max_size;       /* +0x10 */
    int32_t        cur_size;       /* +0x14 */
    int32_t        write_bit;      /* +0x18 */
    int32_t        read_count;     /* +0x1C */
    int32_t        read_bit;       /* +0x20 */
    uint8_t        allow_overflow; /* +0x24 */
    uint8_t        overflowed;     /* +0x25 */
    uint16_t       pad_26;         /* +0x26 */
    uint64_t       temp_value;     /* +0x28 */
} sh_net_bitmsg;

/* Bit-exact idBitMsg writer/reader mirroring idBitMsg::WriteBits/WriteString/ReadBits/ReadString. */
typedef struct sh_net_bitwriter {
    uint8_t *buf;
    size_t   cap;
    size_t   byte_pos;
    int      bit_pos;
    uint64_t temp;
    int      overflow;
} sh_net_bitwriter;

typedef struct sh_net_bitreader {
    const uint8_t *buf;
    size_t         size;
    size_t         byte_pos;
    int            bit_pos;
    int            overflow;
} sh_net_bitreader;

void     sh_net_bw_init(sh_net_bitwriter *bw, uint8_t *buf, size_t cap);
int      sh_net_bw_write_bits(sh_net_bitwriter *bw, uint32_t value, int num_bits);
int      sh_net_bw_write_string(sh_net_bitwriter *bw, const char *str, size_t max_chars);
size_t   sh_net_bw_size(const sh_net_bitwriter *bw);

void     sh_net_br_init(sh_net_bitreader *br, const uint8_t *buf, size_t size);
int      sh_net_br_read_bits(sh_net_bitreader *br, int num_bits, uint32_t *out_value);
int      sh_net_br_read_string(sh_net_bitreader *br, char *out, size_t out_cap);

/* Verified stock SnapMap wire encoders (pure, testable under SH_SCRIPT_PURE). */
int sh_net_encode_snap_message(uint8_t *buf, size_t cap, const char *text, int32_t style, size_t *out_len);
int sh_net_encode_spawn_id24(uint8_t *buf, size_t cap, uint32_t spawn_id, size_t *out_len);
int sh_net_encode_play_sound(uint8_t *buf, size_t cap, int32_t speaker_id, int32_t sound_id, int32_t flags, size_t *out_len);
int sh_net_encode_stop_id(uint8_t *buf, size_t cap, int32_t id, size_t *out_len);
int sh_net_encode_play_music(uint8_t *buf, size_t cap, int32_t music_id, int32_t music_type, size_t *out_len);
int sh_net_encode_hide_show(uint8_t *buf, size_t cap, const int32_t *hide_ids, int hide_count,
                            const int32_t *show_ids, int show_count, size_t *out_len);

/* Custom wire byte 0x32 packet framing (magic 'S','H', version 1, subop, mod salt, channel, typed payload). */
typedef struct sh_net_custom_hdr {
    uint8_t version;
    uint8_t subop;
    char    salt[SH_NET_MAX_SALT_LEN + 1];
    char    channel[SH_NET_MAX_CHANNEL_LEN + 1];
    size_t  payload_off;
} sh_net_custom_hdr;

int sh_net_custom_parse_header(const uint8_t *pkt, size_t len, sh_net_custom_hdr *out);
int sh_net_custom_encode_lua(struct lua_State *L, int val_idx, uint8_t subop,
                             const char *salt, const char *channel,
                             uint8_t *out_buf, size_t out_cap, size_t *out_len,
                             char *err_out, size_t err_cap);
int sh_net_custom_decode_lua(struct lua_State *L, const uint8_t *pkt, size_t len,
                             sh_net_custom_hdr *out_hdr);

/* Engine seam (fake injected in SH_SCRIPT_PURE tests; real engine adapter in DLL). */
typedef struct sh_script_net_engine {
    int       (*is_host)(void);
    int       (*is_multiplayer)(void);
    int       (*peer_count)(void);
    /* This machine's peer index on the host: idLobby +0x1E94 (peerIndexOnHost, set from the host's hello ack by
     * idLobby::HandleHelloAck, VK 0x1418010D0 / GL 0x141801CD0); -1 on the host, in solo play or with no lobby. */
    int       (*local_peer)(void);
    /* Maps an idPlayer* to its remote peer mask (1<<peer or 0) and local flag (0/1).
     * Returns 1 on valid player, 0 when unreadable. */
    int       (*player_target)(void *player, uint16_t *out_mask, int *out_is_local, int *out_peer_index);
    /* Delivers a pre-encoded stock reliable game message locally (also_local) and/or to
     * connected remote peers matching peer_mask. Returns 1 on success. */
    int       (*send_reliable)(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask);
    /* Monotonic clock in milliseconds for rate-limit windowing (optional; defaults to GetTickCount64). */
    uint64_t  (*now_ms)(void);
    /* Sends a custom wire byte 0x32 packet to host (to_host=1) or remote peers in peer_mask (to_host=0). */
    int       (*send_custom)(const uint8_t *pkt, size_t len, int to_host, uint16_t peer_mask);
    /* Lazily installs the idLobby::HandleReliableMsg detour (optional). */
    int       (*ensure_recv_hook)(void);
    /* The host's peer index in this peer's lobby (idLobby +0x1E90), -1 when this peer hosts or there is none.
     * Replicated-variable writes are accepted only from it. NULL: no write is accepted. */
    int       (*host_peer)(void);
    /* A connected peer's queued, unacknowledged reliable bytes (the counter QueueReliableMessage checks), or -1
     * when that peer is not connected. NULL: sends are not held. */
    int       (*peer_unacked)(int peer);
    /* The acting lobby's users with a valid lobbyUserID, in lobby order: the count written (0 with no lobby or no
     * users). NULL: the session has no people but the local one. */
    int       (*users)(sh_net_user *out, int cap);
    /* The lobbyUserID a player slot (0..11) belongs to: idGameLocal +0x49D494 + slot * 8 (u32, then u8; 0 / 0xFF is
     * none), written by SetupPlayer and the snapshot reader on every machine. 1 with *key, 0 when the slot is free. */
    int       (*slot_user)(int slot, uint64_t *key);
    int       (*is_admin)(void);
    int       (*voice_state)(uint64_t key);
    unsigned  (*chat_groups)(int team_only);
    int       (*say)(const char *text, unsigned groups);
    int       (*print_chat)(const char *text, const char *speaker);
    int       (*local_camera)(uint32_t spawn_id, int activate);
    int batch_custom; /* defer data frames to the per-peer pump */
} sh_script_net_engine;

/* Sets the engine seam, and tells the runtime how many other machines the session has (sh_script_set_remote_peers:
 * peer_count less this one). */
void sh_script_net_set_engine(const sh_script_net_engine *engine);
void sh_script_net_register(void);
void sh_script_net_reset(void);
/* The peer part (script_api_net_peer.c): net.peers, net.peer, net.slot_player, player:slot and the peer methods. */
void sh_script_net_peer_register(void);

/* One owner-thread notification per user, even when the lobby changes a whole batch. */
void sh_script_net_peer_join(uint64_t key);
void sh_script_net_left(uint16_t mask);
void sh_script_net_peer_leave(uint64_t key, const char *reason);
void sh_script_net_player_join(void *player);
int  sh_script_net_voice(uint64_t key);
void sh_script_net_chat(uint64_t key, const char *text, unsigned groups);
/* Queue reads the wire only after entry. Negative cancels, zero passes through,
 * positive is the replacement byte count including the original identity and group. */
int sh_script_net_filter_chat(int type, int sender, const sh_net_bitmsg *wire,
                              uint8_t replacement[SH_NET_CHAT_MAX + 7]);

#ifndef SH_SCRIPT_PURE
void sh_net_hooks_install(const uint8_t *module_base, void **session);
void sh_net_hooks_open(void);
int sh_net_native_admin(void);
int sh_net_native_voice(uint64_t key);
unsigned sh_net_native_groups(int team_only);
int sh_net_native_say(const char *text, unsigned groups);
int sh_net_native_print(const char *text, const char *speaker);
void *sh_net_acting_lobby(void);
#endif

/* ---- people (the peer part, script_api_net_peer.c, builds its rows on these) ---- */

/* Read the session's people and note who came and went: a person seen again after an absence gets a new presence
 * generation. Writes up to `cap` present people (lobby order) with their generations; returns the count. */
int  sh_script_net_people(sh_net_user *out, uint32_t *gens, int cap);
/* 1 with *out when the presence `gen` is in the session now; 0 when that person left (or left and came back). */
int  sh_script_net_person(uint32_t gen, sh_net_user *out);
/* The session's record of the presence `gen` (the object behind a peer handle), or NULL once that person left. */
void *sh_script_net_presence(uint32_t gen);
/* The person a peer handle at `idx` names, refreshed: 1 with *out, 0 when stale. Raises when it is no peer handle. */
int  sh_script_net_check_peer(struct lua_State *L, int idx, const char *call, sh_net_user *out);
/* 1 with the presence in *gen when the value at `idx` is a peer handle; 0 otherwise. */
int  sh_script_net_is_peer(struct lua_State *L, int idx, uint32_t *gen);
/* The player slot (0..11) of a player entity, or -1. */
int  sh_script_net_slot_of(void *player);
/* The player entity in a slot, or NULL. */
void *sh_script_net_slot_player(int slot);
/* The person a player slot belongs to: 1 with *key. */
int  sh_script_net_slot_key(int slot, uint64_t *key);

/* Incoming wire byte 0x32 intercept (called by idLobby::HandleReliableMsg detour & pure tests).
 * Returns 1 when msg carried wire byte 0x32 with 'SH' magic and was consumed, 0 to forward to orig. */
int  sh_script_net_handle_reliable_msg(int sender_peer, sh_net_bitmsg *msg);
/* Direct raw custom packet receive (bytes after wire byte 0x32). Returns 1 if valid & accepted. */
int  sh_script_net_receive_raw(int sender_peer, const uint8_t *pkt, size_t len);
/* Drains any queued incoming 0x32 packets on the owning script thread (registered as a per-frame ticker). */
void sh_script_net_pump(void);
/* A late joiner's state: sends `salt`'s replicated variables (VAR_SYNC) and then its entity net vars (ENT_SYNC) to
 * each peer in `peer_mask`, as much as that peer's local queue has room for now (half of SH_NET_TX_QUEUE_BYTES, the
 * other half kept for live traffic); the pump sends the rest as acknowledgements make room. A client asks for it with
 * SYNC_REQ once its own scripts run, so nothing is sent before it can be received. 0 when no peer in the mask is
 * connected. */
int  sh_script_net_sync_vars(const char *salt, uint16_t peer_mask);
/* Sync work still owed to `peer` (any mod), for tests and the census: 1 while a job remains. */
int  sh_script_net_sync_pending(int peer);
/* Sends what the local queue holds as each peer's acknowledgements make room (also run by the per-frame pump). */
void sh_script_net_drain(void);
/* Bytes the local queue holds for a peer (0..15), or for the host (SH_NET_MAX_PEERS). */
uint32_t sh_script_net_queued_bytes(int target);
/* Effective unacknowledged byte load: queued_bytes, or SH_NET_UNACKED_LIMIT at the packet limit or half of
 * queue_cap (idReliableQueue::Append drops on count == capacity as well as on bytes + 1 + len >= 8000). */
int  sh_script_net_effective_unacked(int queued_bytes, int queued_count, int queue_cap);
/* The receive cap: 1 when `len` more bytes from `peer` fit its window (and are charged), else 0. */
int  sh_script_net_rx_admit(int peer, size_t len);

/* Read-only snapshot of live 0x32 co-op wire backpressure, batch coalescing, and replicated variable counts. */
typedef struct sh_net_peer_wire_stats {
    int      peer;
    int      connected;
    uint32_t tx_queue_bytes;
    uint32_t tx_queue_frames;
    int      unacked_bytes;
    uint32_t rx_window_bytes;
    int      sync_pending;
} sh_net_peer_wire_stats;

typedef struct sh_net_wire_stats {
    uint32_t tx_queue_cap;
    uint32_t unacked_throttle;
    uint32_t unacked_drop_cliff;
    uint32_t rx_budget_cap;
    uint32_t max_global_vars;
    uint32_t max_entity_vars;
    uint32_t active_global_vars;
    uint32_t active_entity_vars;
    uint32_t active_listeners;
    uint32_t rx_queue_frames;
    uint32_t batch_packets;
    uint32_t batch_coalesced_frames;
    uint32_t host_tx_queue_bytes;
    uint32_t host_tx_queue_frames;
    int      host_unacked_bytes;
    int      connected_peers;
    sh_net_peer_wire_stats peers[SH_NET_MAX_PEERS];
} sh_net_wire_stats;

void sh_script_net_get_wire_stats(sh_net_wire_stats *out);

/* Product control frames (scope 0). The frame is 'S','H',1,SH_NET_SUBOP_PRODUCT,0, then the body. */
size_t sh_net_product_frame(uint8_t *out, size_t cap, const uint8_t *body, size_t len);
/* The body of a product frame (bytes after wire byte 0x32), or NULL. */
const uint8_t *sh_net_product_body(const uint8_t *pkt, size_t len, size_t *body_len);
/* Where received product frames go (modlobby.c); NULL drops them. Runs inside the receive call. */
typedef void (*sh_net_product_fn)(int sender_peer, const uint8_t *body, size_t len);
void sh_script_net_set_product_receiver(sh_net_product_fn fn);
struct sh_hud_keys;
typedef void (*sh_net_hud_fn)(int peer, unsigned slot, uint32_t id, const struct sh_hud_keys *keys);
void sh_script_net_set_hud_receiver(sh_net_hud_fn fn);
typedef void (*sh_net_skin_fn)(int peer, unsigned slot, uint32_t id, const char *key);
void sh_script_net_set_skin_receiver(sh_net_skin_fn fn);

/* Scope 0 client -> host physical modifier key bitmask (SHIFT/CTRL/ALT) for cmd:key_held on remote players. */
int     sh_script_net_send_input_mods(uint8_t mod_mask);
uint8_t sh_script_net_peer_input_mods(int peer);
int     sh_script_net_player_peer(void *player);
int     sh_script_net_magazine(int peer, const sh_mag_message *message);
void    sh_script_net_ensure_recv(void);

/* Clean C host-broadcast helpers usable from other backend subsystems and future Phase 6 lanes. */
int sh_script_net_broadcast_message(uint16_t peer_mask, int also_local, const char *text, int32_t style);
int sh_script_net_broadcast_transmission(uint16_t peer_mask, int also_local, uint32_t spawn_id);
int sh_script_net_broadcast_codex(uint16_t peer_mask, int also_local, uint32_t spawn_id);
int sh_script_net_play_ai_sound(struct lua_State *L, uint32_t spawn, uint32_t resource, unsigned channel);
int sh_script_net_broadcast_play_sound(uint16_t peer_mask, int also_local, int32_t speaker_id,
                                       int32_t sound_id, int32_t flags);
int sh_script_net_broadcast_stop_sound(uint16_t peer_mask, int also_local, int32_t speaker_id);
int sh_script_net_broadcast_play_music(uint16_t peer_mask, int also_local, int32_t music_id, int32_t music_type);
int sh_script_net_broadcast_stop_music(uint16_t peer_mask, int also_local, int32_t music_id);
int sh_script_net_broadcast_camera(uint16_t peer_mask, int also_local, uint32_t spawn_id, int activate);
int sh_script_net_broadcast_hide_show(uint16_t peer_mask, int also_local, const int32_t *hide_ids, int hide_count,
                                      const int32_t *show_ids, int show_count);

#ifndef SH_SCRIPT_PURE
int sh_script_net_install(const uint8_t *module_base);
/* Session global decoded from GetPeerMask during net installation. */
void **sh_script_net_session_slot(void);
/* The lobby's transport, bound when the co-op lobby binds (not when a script first calls net.*): resolves the
 * reliable queue and installs the HandleReliableMsg detour. Idempotent; 1 when the detour is in. */
int sh_script_net_bind_lobby_transport(const uint8_t *module_base);
/* Inside a HandleReliableMsg call on this thread: the sending peer's index with *lobby set to the lobby it came
 * through; -1 (and NULL) outside one. */
int sh_script_net_current_sender(void **lobby);
/* Sends one product frame to `peer` of `lobby` when that peer's reliable queue has room. 1 when queued. */
int sh_script_net_send_product(void *lobby, int peer, const uint8_t *body, size_t len);
/* A peer's queued, unacknowledged reliable bytes in `lobby`, or -1 when it is not connected. */
int sh_script_net_lobby_peer_unacked(void *lobby, int peer);
#endif

/* Verified instruction offsets inside NetPlayerPeerMask and NetLobbySendToPeers (VK & GL identical). */
#define SH_NET_PEERMASK_SESSION_OFF    0x0Du   /* 48 8B 0D <disp32> -> publication_session_slot */
#define SH_NET_PEERMASK_GAME_OFF       0x26u   /* 48 8B 0D <disp32> -> game_manager_slot */
#define SH_NET_SENDPEERS_COMMON_OFF    0x1Bu   /* 48 8B 0D <disp32> -> validator_manager (idCommonLocal*) */
#define SH_NET_HANDLE_RELIABLE_STOLEN  20u     /* Clean PI prologue of idLobby::HandleReliableMsg (VK & GL):
                                                * (lobby rcx, peerIndex edx, idBitMsg *r8); the body keeps
                                                * rdi = lobby, r12 = movsxd peer, r15 = msg (bytes at +0x48) */
#define SH_NET_LOBBY_HOST_PEER_OFF     0x1E90u /* idLobby::hostPeer (int) verified in SendToHost (VK & GL) */
#define SH_NET_LOBBY_PEER_ON_HOST_OFF  0x1E94u /* idLobby::peerIndexOnHost (int), HandleHelloAck (VK & GL) */
#define SH_NET_LOBBY_USERS_OFF         0x4E20u /* lobbyUser_t ** (idList data), compacted on removal (VK & GL) */
#define SH_NET_LOBBY_USER_COUNT_OFF    0x4E28u /* int */
#define SH_NET_USER_PEER_OFF           0x10u   /* lobbyUser_t::peerIndexOnHost (int) */
#define SH_NET_USER_ID_OFF             0x14u   /* lobbyUserID: u32, then u8 at +0x18; 0 / 0xFF is none */
#define SH_NET_USER_ID_HI_OFF          0x18u
#define SH_NET_USER_PING_OFF           0x1Cu   /* signed ms, lobby message 0x25 */
#define SH_NET_USER_TEAM_OFF           0x65Cu  /* lobby slot +0x168 reads this int */
#define SH_NET_USER_NAME_OFF           0x681u  /* char[], the name the lobby prints for the user */
#define SH_NET_GAME_SLOT_USERS_OFF     0x49D494u /* idGameLocal: 12 x 8-byte lobbyUserID per player slot (VK & GL) */

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_NET_H */
