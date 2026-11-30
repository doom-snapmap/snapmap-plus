/* audio_decode.h -- Plain PCM audio file decoder (.wav RIFF/WAVE, pluggable for .ogg).
 * Pure C, zero external dependencies, fuzz-safe bounds checking. */
#ifndef SH_AUDIO_DECODE_H
#define SH_AUDIO_DECODE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SH_AUDIO_DECODE_OK              1
#define SH_AUDIO_DECODE_ERR_INVALID     0
#define SH_AUDIO_DECODE_ERR_UNSUPPORTED (-1)
#define SH_AUDIO_DECODE_ERR_OGG_UNIMPL  (-2)
#define SH_AUDIO_DECODE_ERR_OOM         (-3)

/* Hard safety cap on decoded duration (10 minutes at 48 kHz = 28.8M frames)
 * so malformed headers cannot trigger unbounded allocations. */
#define SH_AUDIO_DECODE_MAX_FRAMES      (48000u * 600u)
#define SH_AUDIO_DECODE_MIN_RATE        4000u
#define SH_AUDIO_DECODE_MAX_RATE        192000u

typedef struct sh_audio_pcm {
    float   *samples;      /* interleaved float32 in [-1, 1], frame_count * channels (malloc'd) */
    uint32_t frame_count;
    uint32_t sample_rate;
    uint16_t channels;     /* 1 (mono) or 2 (stereo) */
} sh_audio_pcm;

typedef int (*sh_audio_decoder_fn)(const uint8_t *bytes, size_t len, sh_audio_pcm *out);

/* Decode a RIFF/WAVE file into interleaved float32 PCM.
 * Supports PCM (8-bit unsigned, 16-bit/24-bit/32-bit signed LE), IEEE float32 LE,
 * WAVE_FORMAT_EXTENSIBLE (PCM/IEEE float), mono & stereo, arbitrary sample rates,
 * and skips non-fmt/data chunks (JUNK, LIST, INFO, bext, fact, smpl, etc.).
 * Returns SH_AUDIO_DECODE_OK (1) on success, <= 0 on failure (out is zeroed). */
int  sh_audio_decode_wav(const uint8_t *bytes, size_t len, sh_audio_pcm *out);

/* Format-dispatching decoder (WAV now; Ogg/Vorbis cleanly detected and pluggable). */
int  sh_audio_decode(const uint8_t *bytes, size_t len, sh_audio_pcm *out);

/* Release a decoded PCM buffer and zero *pcm. Safe on NULL or already-freed structs. */
void sh_audio_pcm_free(sh_audio_pcm *pcm);

/* Human-readable reason string for a decode status code. */
const char *sh_audio_decode_reason(int code);

#ifdef __cplusplus
}
#endif

#endif /* SH_AUDIO_DECODE_H */
