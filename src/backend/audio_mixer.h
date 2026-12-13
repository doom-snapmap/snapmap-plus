/* audio_mixer.h -- Real-time lock-free/spinlock-safe AkAudioInput software PCM mixer.
 *
 * Outputs 48 kHz planar float32 frames into Wwise's AkAudioBuffer:
 *   - Up to 32 simultaneous voices with per-voice linear gain, pitch/sample-rate
 *     linear-interpolation resampling, looping, fade-out, and clean AK_NoMoreData completion.
 *   - Shared 2D stereo mix bus (one Wwise AkAudioInput voice mixing all active 2D voices)
 *     PLUS per-playingID multiplexed 3D mono Wwise spatialized voices (positioned via
 *     Wwise SetPosition with idTech Z-up -> Wwise Y-up conversion).
 *   - Audio-thread safe: zero heap allocations, frees, Lua calls, or Wwise calls inside
 *     the Wwise Execute / GetFormat / GetGain callbacks.
 *   - Reusable directly from Lua (audio.play_wav) and C (Phase 5 speech/TTS baked PCM). */
#ifndef SH_AUDIO_MIXER_H
#define SH_AUDIO_MIXER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_AUDIO_MIXER_RATE         48000u
#define SH_AUDIO_MIXER_MAX_VOICES   32

/* Reserved Wwise game object IDs for the PCM mixer:
 *   SH_AUDIO_MIXER_2D_OBJ:        dedicated registered object for the shared 2D stereo mix bus
 *                                 (Wwise rejects AK_INVALID_GAME_OBJECT == ~0 on PostEvent).
 *   SH_AUDIO_MIXER_TEMP_OBJ_BASE: range for temporary world-positioned 3D PCM voices.
 * Distinct from entity numbers (0..0x3FFF), SH_AUDIO_GAMEOBJ_ENT0 (0x10000), and GLOBAL (~0). */
#define SH_AUDIO_MIXER_2D_OBJ        0x1FFFFULL
#define SH_AUDIO_MIXER_TEMP_OBJ_BASE 0x20000ULL

/* Wwise 2015.1 (v113) AKRESULT values used by AkAudioInput Execute. */
#define SH_AK_FAIL                  2u
#define SH_AK_NO_MORE_DATA          17u  /* AK_NoMoreData */
#define SH_AK_DATA_READY            45u  /* AK_DataReady */

/* Wwise 2015.1 AkChannelConfig packed words:
 *   bits 0..7 = uNumChannels, bits 8..11 = eConfigType (1 = Standard), bits 12..31 = uChannelMask. */
#define SH_AK_CHCFG_MONO            0x00004101u /* 1 ch, Standard, Front Center (0x4) */
#define SH_AK_CHCFG_STEREO          0x00003102u /* 2 ch, Standard, Front L|R (0x3) */

/* Wwise 2015.1 AkAudioFormat format word:
 *   bits 0..5 = uBitsPerSample (32), bits 6..15 = uBlockAlign (4*ch),
 *   bits 16..17 = uTypeID (1 = AK_FLOAT), bit 18 = uInterleaveID (1 = AK_NONINTERLEAVED). */
#define SH_AK_FMT_FLOAT32_MONO      (32u | (4u << 6) | (1u << 16) | (1u << 18))
#define SH_AK_FMT_FLOAT32_STEREO    (32u | (8u << 6) | (1u << 16) | (1u << 18))

/* Exact 12-byte Wwise 2015.1 AkAudioFormat layout (verified in VK 0x141CDEB40 / GL 0x141CF8E80). */
typedef struct sh_ak_audio_format {
    uint32_t uSampleRate;
    uint32_t channelConfig;
    uint32_t uFormatWord;
} sh_ak_audio_format;

/* Exact 24-byte Wwise 2015.1 AkAudioBuffer layout (verified in VK 0x141CDE950 / 0x141CDE360). */
typedef struct sh_ak_audio_buffer {
    void    *pData;          /* planar float32: ch c at (float*)pData + c * uMaxFrames */
    uint32_t channelConfig;  /* low byte = uNumChannels */
    uint32_t eState;         /* AKRESULT: SH_AK_DATA_READY or SH_AK_NO_MORE_DATA */
    uint16_t uMaxFrames;     /* capacity in frames per channel */
    uint16_t uValidFrames;   /* frames written by Execute */
    uint32_t uPad;
} sh_ak_audio_buffer;

/* Playback options for sh_audio_mixer_play_pcm / sh_audio_mixer_play_pcm_take. */
typedef struct sh_audio_play_opts {
    double   seek;       /* initial playback time in seconds */
    float    volume;     /* linear gain (<= 0 uses silent; negative or 0 with default helper -> 1.0) */
    float    pitch;      /* playback speed multiplier (clamped [0.1, 4.0]; 0 -> 1.0) */
    int      loop;       /* 0 = one-shot, 1 = loop */
    int      is_3d;      /* 0 = 2D stereo mix bus, 1 = 3D spatialized Wwise voice */
    uint64_t game_obj;   /* 0 = global (2D) or temp 3D object; non-zero = entity/custom game object */
    int      has_pos;    /* 1 if pos[] is valid */
    float    pos[3];     /* idTech Z-up world position */
    float    min_dist;   /* optional attenuation hint (0 = default) */
    float    max_dist;   /* optional attenuation hint (0 = default) */
} sh_audio_play_opts;

/* Backend hooks connecting the pure mixer to Wwise (or test fakes). */
typedef struct sh_audio_mixer_backend {
    int      (*ensure_ready)(void);
    uint32_t (*post_event)(uint32_t event_id, uint64_t game_obj);
    int      (*stop_playing)(uint32_t playing_id, int fade_ms);
    int      (*register_obj)(uint64_t game_obj, uint32_t flags);
    int      (*unregister_obj)(uint64_t game_obj);
    int      (*set_position)(uint64_t game_obj, const float pos[3], const float fwd[3], const float up[3]);
} sh_audio_mixer_backend;

void     sh_audio_mixer_set_backend(const sh_audio_mixer_backend *backend);

/* Play interleaved float32 PCM, taking ownership of malloc'd `samples` (freed on failure or completion).
 * Returns a non-zero voice ID on success, or 0 on failure. */
uint32_t sh_audio_mixer_play_pcm_take(float *samples, uint32_t frame_count,
                                      uint32_t sample_rate, uint16_t channels,
                                      const sh_audio_play_opts *opts);

/* Play interleaved float32 PCM by copying `samples` (caller retains ownership of `samples`).
 * Shared C entry point for both Lua audio.play_wav and baked speech PCM. */
uint32_t sh_audio_mixer_play_pcm(const float *samples, uint32_t frame_count,
                                 uint32_t sample_rate, uint16_t channels,
                                 const sh_audio_play_opts *opts);

/* Per-voice and global playback controls (main thread). */
int      sh_audio_mixer_stop_voice(uint32_t voice_id, int fade_ms);
void     sh_audio_mixer_stop_all(int fade_ms);
int      sh_audio_mixer_set_volume(uint32_t voice_id, float volume);
int      sh_audio_mixer_set_pitch(uint32_t voice_id, float pitch);
int      sh_audio_mixer_set_voice_position(uint32_t voice_id, const float pos[3]);
int      sh_audio_mixer_is_playing(uint32_t voice_id);
int      sh_audio_mixer_active_count(void);
uint32_t sh_audio_mixer_voice_playing_id(uint32_t voice_id);
uint32_t sh_audio_mixer_bus_2d_playing_id(void);

typedef struct sh_audio_voice_state {
    double time, length;
    float volume, pitch, level;
    int loop;
} sh_audio_voice_state;

/* A negative seek only reads. Both operations share the render thread's lock. */
int sh_audio_mixer_voice_state(uint32_t id, double seek, sh_audio_voice_state *out);

/* Main-thread deferred cleanup: frees buffers and unregisters temporary 3D game objects
 * for voices that finished on the Wwise audio thread. */
void     sh_audio_mixer_reclaim(void);

/* Mandatory map_end teardown: immediately silences and frees all voices, stops all
 * mixer-owned Wwise playing IDs, and unregisters all temporary 3D game objects. */
void     sh_audio_mixer_reset(void);

/* Wwise AkAudioInput callbacks (audio-thread safe, zero allocations). */
void     sh_audio_mixer_ak_execute(uint32_t playing_id, sh_ak_audio_buffer *io_buf);
void     sh_audio_mixer_ak_get_format(uint32_t playing_id, sh_ak_audio_format *io_fmt);
float    sh_audio_mixer_ak_get_gain(uint32_t playing_id);

#ifdef __cplusplus
}
#endif

#endif /* SH_AUDIO_MIXER_H */
