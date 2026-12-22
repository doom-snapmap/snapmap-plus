/* Audio Engine API. The public Lua contract is generated from src/sdk/api/audio. */
#ifndef SH_SCRIPT_API_AUDIO_H
#define SH_SCRIPT_API_AUDIO_H

#include <stddef.h>
#include <stdint.h>
#include "../../../signatures.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_AUDIO_GAMEOBJ_GLOBAL 0xFFFFFFFFFFFFFFFFULL
/* Non-zero Wwise game object ID used for entity 0 (player1), since Wwise
 * reserves AkGameObjectID == 0 as AK_INVALID_GAME_OBJECT. Well above MAX_GENTITIES (0x4000). */
#define SH_AUDIO_GAMEOBJ_ENT0   0x10000ULL

/* RIP-relative MOV offsets inside AudioBankLoad (VK 0x1D28980 / GL 0x1D42F00):
 *   +0x1E: 48 8B 0D <disp32> -> g_pBankMgr (CAkBankMgr **)
 *   +0x41: 48 8B 05 <disp32> -> g_pDefaultBankCallback (AkBankCallbackFunc *) */
#define SH_AUDIO_LOADBANK_MGR_OFF 0x1Eu
#define SH_AUDIO_LOADBANK_CB_OFF  0x41u

struct lua_State;
typedef struct sh_audio_send { uint32_t bus; float level; } sh_audio_send;

typedef struct sh_script_audio_engine {
    uint32_t (*id_from_string)(const char *name);
    uint32_t (*post_event)(uint32_t event_id, uint64_t game_obj);
    int      (*stop_playing)(uint32_t playing_id, int fade_ms);
    int      (*stop_all)(uint64_t game_obj);
    int      (*set_rtpc)(const char *name, float val, uint64_t game_obj, int fade_ms);
    int      (*set_state)(uint32_t group_id, uint32_t state_id);
    int      (*set_switch)(const char *group, const char *state, uint64_t game_obj);
    int      (*register_obj)(uint64_t game_obj, uint32_t flags);
    int      (*unregister_obj)(uint64_t game_obj);
    int      (*set_position)(uint64_t game_obj, const float pos[3], const float fwd[3], const float up[3]);
    uint64_t (*entity_game_obj)(void *ent);
    int      (*pcm_available)(void);
    /* Optional Phase 5 PCM / WAV seams (zero-init safe when omitted in legacy tests):
     *   load_bank_mem: loads a v113 .bnk from process-pinned memory via CAkBankMgr (1 = ok/already loaded)
     *   read_asset:    sandboxed read of a mod-relative asset path ("sound/x.wav" -> mods/<salt>/...)
     *   free_asset:    frees bytes returned by read_asset */
    int      (*load_bank_mem)(const void *data, uint32_t size, uint32_t bank_id);
    int      (*read_asset)(const char *salt, const char *rel_path, uint8_t **out_bytes, size_t *out_len);
    void     (*free_asset)(uint8_t *bytes);
    /* Optional. An event of the mod's own sound bank, by the id of the name its author gave it: the id the served
     * bank holds it under (modbundle.h, the sound rules), or 0 when no bank of the mod holds that event. */
    uint32_t (*own_event)(const char *salt, uint32_t event_id);
    /* Game-thread calls. Wwise's end notification writes only to the supplied token. */
    uint32_t (*post_end)(uint32_t event_id, uint64_t object, volatile long *ended);
    void (*cancel_end)(uint32_t playing_id);
    int (*state)(const char *group, uint32_t *state);
    int (*rtpc)(const char *name, uint64_t object, float *value);
    int (*action)(uint32_t event, int action, uint64_t object, int ms, int curve, uint32_t playing);
    int (*aux)(uint64_t object, const sh_audio_send *sends, uint32_t count);
    int (*dry)(uint64_t object, float level);
    int (*occlusion)(uint64_t object, uint32_t listener, float obstruction, float occlusion);
    int (*scale)(uint64_t object, float factor);
    int (*rtpc_fade)(const char *name, float value, uint64_t object, int ms, int curve, int bypass);
    int (*stop_fade)(uint32_t playing, int ms, int curve);
    void *(*system)(void);
    void (*intern)(const char **dest, const char *name);
    const char *(*shader_name)(const void *shader);
    int (*send_ai)(struct lua_State *L, uint32_t spawn, uint32_t resource, unsigned channel);
} sh_script_audio_engine;

void sh_script_audio_set_engine(const sh_script_audio_engine *engine);
void sh_audio_world_register(void);
#ifdef SH_SCRIPT_PURE
void sh_audio_world_fixture(const void *w);
#endif
void sh_script_audio_register(void);
int sh_audio_push_sound(struct lua_State *L, void *ctx);
int sh_audio_filter_sound(struct lua_State *L, int first, int count, void *ctx);
void sh_script_audio_tick(void);
void sh_script_audio_reset(void);

/* Pure coordinate & entity-ID helpers (testable under SH_SCRIPT_PURE):
 *   sh_script_audio_to_wwise_pos: converts idTech Z-up (x, y, z) pos/fwd/up
 *     into DOOM 2016's Wwise Y-up AkSoundPosition (x, z, y) layout.
 *   sh_script_audio_entity_obj_id: maps engine entity numbers to non-zero
 *     Wwise game object IDs (entity 0 -> SH_AUDIO_GAMEOBJ_ENT0; invalid/world -> GLOBAL). */
void     sh_script_audio_to_wwise_pos(const float pos[3], const float fwd[3], const float up[3], float out_sp[9]);
uint64_t sh_script_audio_entity_obj_id(int32_t ent_num);

/* Native/C extension seam for compiled-in AkAudioInput PCM synthesis (e.g. TTS
 * or procedural audio bridges). Cleared automatically on map_end. */
int  sh_script_audio_set_pcm_callbacks(void *execute_fn, void *format_fn, void *gain_fn);

#ifndef SH_SCRIPT_PURE
int sh_script_audio_install(const uint8_t *module_base);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_AUDIO_H */
