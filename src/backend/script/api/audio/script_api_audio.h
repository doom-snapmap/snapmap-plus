/* script_api_audio.h -- Wwise Audio, Music & AkAudioInput PCM synthesis seam
 * (Pillar 9 of the DOOM 2016 Engine API). Pure half builds under SH_SCRIPT_PURE.
 *
 * Lua global `audio`:
 *   audio.id(name)                            -> uint32 Wwise ID (GetIDFromString)
 *   audio.post_event(name_or_id, [ent])       -> playing_id (auto-stopped on map_end)
 *   audio.stop_playing(playing_id, [fade_ms]) -> bool
 *   audio.stop_all([ent])                     -> bool
 *   audio.set_rtpc(name, val, [ent], [fade_ms]) -> bool
 *   audio.set_state(group, state)             -> bool
 *   audio.set_switch(group, state, [ent])     -> bool
 *   audio.register_obj(id, [flags])           -> bool (auto-unregistered on map_end)
 *   audio.unregister_obj(id)                  -> bool
 *   audio.set_position(ent_or_id, pos, [fwd], [up]) -> bool
 *   audio.pcm_available()                     -> bool (compiled-in AkAudioInput seam)
 *   audio.play_wav(path, [opts])              -> voice_id (0 on failure; 2D bus or 3D spatialized)
 *   audio.stop_voice(voice_id, [fade_ms])     -> bool
 *   audio.stop_all_voices([fade_ms])          -> bool
 *   audio.set_voice_volume(voice_id, volume)  -> bool
 *   audio.is_voice_playing(voice_id)          -> bool
 */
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
} sh_script_audio_engine;

void sh_script_audio_set_engine(const sh_script_audio_engine *engine);
void sh_script_audio_register(void);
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

enum sh_audio_sig {
    SH_AUDIO_SIG_GET_ID,
    SH_AUDIO_SIG_POST_EVENT,
    SH_AUDIO_SIG_STOP_PLAYING,
    SH_AUDIO_SIG_STOP_ALL,
    SH_AUDIO_SIG_SET_RTPC,
    SH_AUDIO_SIG_SET_STATE,
    SH_AUDIO_SIG_SET_SWITCH,
    SH_AUDIO_SIG_REGISTER_OBJ,
    SH_AUDIO_SIG_UNREGISTER_OBJ,
    SH_AUDIO_SIG_SET_POSITION,
    SH_AUDIO_SIG_PCM_EXEC_CALLSITE,
    SH_AUDIO_SIG_LOAD_BANK_SYNC,
    SH_AUDIO_SIG_COUNT
};

extern const sig_entry SH_AUDIO_SIGNATURES[];

#ifdef __cplusplus
}
#endif

#endif /* SH_SCRIPT_API_AUDIO_H */
