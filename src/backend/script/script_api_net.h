/* script_api_net.h -- Host-driven stock SnapMap co-op presentation messages
 * (opcodes 0x18 and 0x7D-0x85) and session/peer inspection (Phase 2 Lane M1).
 *
 * All wire layouts are statically verified on DOOM 2016 build 13954591 (VK & GL)
 * against idClientGameMsg_*::Serialize and idBitMsg::WriteBits/ReadBits/WriteString.
 * Pure half (bit-packing, encoders, target routing, rate limiter, Lua bindings)
 * builds standalone under SH_SCRIPT_PURE. */
#ifndef SH_SCRIPT_API_NET_H
#define SH_SCRIPT_API_NET_H

#include <stddef.h>
#include <stdint.h>
#include "../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stock SnapMap reliable game message IDs (wire type = game_id + SH_NET_WIRE_BASE). */
#define SH_NET_WIRE_BASE             0x33u
#define SH_NET_MSG_HIDE_SHOW         0x18  /* idClientGameMsg_UpdateSnapClientHideShow */
#define SH_NET_MSG_SNAP_MESSAGE      0x7D  /* idClientGameMsg_SendSnapMessage */
#define SH_NET_MSG_TRANSMISSION      0x7E  /* idClientGameMsg_SendSnapTransmissionMessage */
#define SH_NET_MSG_CODEX             0x7F  /* idClientGameMsg_SendSnapCodexMessage */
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
#define SH_NET_RATE_BUDGET_BYTES     4096u
#define SH_NET_RATE_WINDOW_MS        250u
#define SH_NET_ENGINE_MAX_MSG        8000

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

/* Engine seam (fake injected in SH_SCRIPT_PURE tests; real engine adapter in DLL). */
typedef struct sh_script_net_engine {
    int       (*is_host)(void);
    int       (*is_multiplayer)(void);
    int       (*peer_count)(void);
    int       (*local_peer)(void);
    /* Maps an idPlayer* to its remote peer mask (1<<peer or 0) and local flag (0/1).
     * Returns 1 on valid player, 0 when unreadable. */
    int       (*player_target)(void *player, uint16_t *out_mask, int *out_is_local, int *out_peer_index);
    /* Delivers a pre-encoded stock reliable game message locally (also_local) and/or to
     * connected remote peers matching peer_mask. Returns 1 on success. */
    int       (*send_reliable)(int msg_id, const uint8_t *payload, size_t len, int also_local, uint16_t peer_mask);
    /* Monotonic clock in milliseconds for rate-limit windowing (optional; defaults to GetTickCount64). */
    uint64_t  (*now_ms)(void);
} sh_script_net_engine;

void sh_script_net_set_engine(const sh_script_net_engine *engine);
void sh_script_net_register(void);
void sh_script_net_reset(void);

/* Clean C host-broadcast helpers usable from other backend subsystems and future Phase 6 lanes. */
int sh_script_net_broadcast_message(uint16_t peer_mask, int also_local, const char *text, int32_t style);
int sh_script_net_broadcast_transmission(uint16_t peer_mask, int also_local, uint32_t spawn_id);
int sh_script_net_broadcast_codex(uint16_t peer_mask, int also_local, uint32_t spawn_id);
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
#endif

/* Verified instruction offsets inside NetPlayerPeerMask and NetLobbySendToPeers (VK & GL identical). */
#define SH_NET_PEERMASK_SESSION_OFF 0x0Du  /* 48 8B 0D <disp32> -> publication_session_slot */
#define SH_NET_PEERMASK_GAME_OFF    0x26u  /* 48 8B 0D <disp32> -> game_manager_slot */
#define SH_NET_SENDPEERS_COMMON_OFF 0x1Bu  /* 48 8B 0D <disp32> -> validator_manager (idCommonLocal*) */

enum sh_net_sig {
    SH_NET_SIG_LOBBY_SEND_TO_PEERS,
    SH_NET_SIG_LOBBY_SEND_TO_USER,
    SH_NET_SIG_LOBBY_QUEUE_RELIABLE,
    SH_NET_SIG_PLAYER_PEER_MASK,
    SH_NET_SIG_GAME_IS_SERVER,
    SH_NET_SIG_GAME_SEND_RELIABLE,
    SH_NET_SIG_GAME_RECEIVE_RELIABLE,
    SH_NET_SIG_COUNT
};

extern const sig_entry SH_NET_SIGNATURES[];

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_NET_H */
