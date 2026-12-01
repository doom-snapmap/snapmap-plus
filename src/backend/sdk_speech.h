/* sdk_speech.h -- Phase 5 Lane A3: `type speech` SDK compiler & Refresh-time PCM baker.
 *
 * Compiles author-written speech declarations (sounds/<name>.decl or audio/<name>.decl):
 *   {
 *     type speech
 *     text "Welcome to the arena, Slayer."
 *     voice "David"       // optional Windows SAPI 5 voice name substring
 *     rate 0              // optional -10..10 (default 0)
 *     pitch 0             // optional -10..10 (default 0, applied via SSML <pitch absmiddle="...">)
 *     volume 100          // optional 0..100 (default 100)
 *     sample_rate 24000   // optional 8000..48000 Hz (default 24000)
 *   }
 *
 * At Refresh / build time, each speech decl is baked ONCE via Windows SAPI 5 into a
 * 16-bit mono PCM RIFF/WAVE file cached by SHA-256 of its normalized fields under
 * `<cache_dir>/<sha256>.wav`. At runtime (Play), zero TTS runs: `audio.play_speech(name, opts)`
 * and `audio.play_wav(name .. ".wav", opts)` play pure PCM directly through the
 * AkAudioInput software mixer (`audio_mixer.h`). */
#ifndef SH_SDK_SPEECH_H
#define SH_SDK_SPEECH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sh_speech_spec {
    char   text[2048];
    char   voice[128];
    int    rate;        /* -10..10, default 0 */
    int    pitch;       /* -10..10, default 0 */
    int    volume;      /* 0..100, default 100 */
    int    sample_rate; /* 8000..48000, default 24000 */
} sh_speech_spec;

/* Returns 1 when `text[0..len)` begins with `{ type speech ... }`, 0 otherwise. */
int sh_sdk_speech_is_decl(const char *text, size_t len);

/* Parse a `type speech` decl into `out`.
 * Returns:
 *   SH_LOOK_SAME    if the decl is not `type speech`
 *   SH_LOOK_CHANGED on valid parse
 *   SH_LOOK_MISTAKE on author mistake (writes diagnostic into `why`)
 *   SH_LOOK_OOM     on allocation failure */
int sh_sdk_speech_parse(const char *path, const char *text, size_t len,
                        sh_speech_spec *out, char *why, size_t why_len);

/* Deterministic 64-hex-char SHA-256 cache key for a speech spec. */
void sh_sdk_speech_cache_key(const sh_speech_spec *spec, char hex65[65]);

/* Translate plain text with optional inline modulation tags into escaped, balanced SAPI 5 XML:
 *   [pitch -10..10]...[/pitch]  (alias [tone ...])
 *   [rate -10..10]...[/rate]    (alias [speed ...])
 *   [volume 0..100]...[/volume]
 *   [emph]...[/emph]
 *   [pause 0..5000]             (milliseconds)
 * Returns the written byte length (excluding NUL). */
size_t sh_sdk_speech_format_xml(const char *utf8, int base_pitch, char *out, size_t cap);

/* Custom synth backend hook (used by pure tests or offline overrides).
 * Writes malloc'd RIFF/WAVE bytes to `*out_wav`/`*out_len`; returns 1 on success, 0 on failure. */
typedef int (*sh_speech_synth_fn)(const sh_speech_spec *spec, uint8_t **out_wav, size_t *out_len,
                                  char *why, size_t why_len);
void sh_sdk_speech_set_synth(sh_speech_synth_fn fn);

/* Bake `spec` to 16-bit mono RIFF/WAVE PCM bytes (`*out_wav`, caller frees).
 * If `cache_dir` is non-NULL, reads/writes `<cache_dir>/<sha256>.wav` atomically so warm
 * refreshes return in <1 ms without touching SAPI. Sets `*cache_hit` (if non-NULL) to 1 on hit.
 * Returns 1 on success, 0 on failure (`why` explains). */
int sh_sdk_speech_bake(const sh_speech_spec *spec, const char *cache_dir,
                       uint8_t **out_wav, size_t *out_len, int *cache_hit,
                       char *why, size_t why_len);

/* The baker a build calls for each decl in sounds/ or audio/ (modbundle.h sh_mb_set_speech_baker): SH_LOOK_SAME
 * when the text is no speech decl, SH_LOOK_MISTAKE with the author's sentence in `why`, or SH_LOOK_CHANGED with the
 * spoken line in *wav (malloc'd), baked through `cache_dir` and registered under `<salt>/<name>` for this process's
 * own Play. A call with `name` NULL begins a build of the mod: its registered lines are forgotten. */
int sh_sdk_speech_build(const char *salt, const char *name, const char *path, const char *text, size_t len,
                        const char *cache_dir, unsigned char **wav, size_t *wav_len, char *why, size_t why_len);

/* In-memory registry of baked speech WAV blobs keyed by `<salt>/<stem>` (lowercased, no .wav/.decl),
 * used alongside modserve's `mods/<salt>/audio/<stem>.wav` so both live Refresh and unit playback work. */
int  sh_sdk_speech_register(const char *salt, const char *stem, const uint8_t *wav, size_t len);
int  sh_sdk_speech_lookup(const char *salt, const char *stem, uint8_t **out_wav, size_t *out_len);
void sh_sdk_speech_clear_mod(const char *salt);
void sh_sdk_speech_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* SH_SDK_SPEECH_H */
