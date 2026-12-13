/* audio_mixer.c -- Real-time AkAudioInput PCM software mixer (2D bus + 3D multiplexed voices). */
#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "audio_mixer.h"
#include "audio_sysbank.h"
#include "audio_decode.h"

#define VOICE_FREE      0
#define VOICE_PENDING   1
#define VOICE_PLAYING   2
#define VOICE_FADING    3
#define VOICE_DONE      4

typedef struct mixer_voice {
    uint32_t voice_id;
    uint32_t playing_id;      /* 3D: dedicated Wwise playingID; 2D: 0 (uses shared 2D bus) */
    uint64_t temp_game_obj;   /* non-zero if mixer registered a temp 3D Wwise game object */
    float   *samples;         /* interleaved float32 PCM, owned by mixer */
    uint32_t frame_count;
    uint32_t sample_rate;
    uint16_t channels;        /* 1 or 2 */
    uint8_t  is_3d;
    uint8_t  loop;
    uint8_t  state;
    double   pos;             /* fractional source frame cursor */
    float    volume;
    float    pitch;
    float    peak;
    uint32_t fade_total;
    uint32_t fade_remaining;
} mixer_voice;

static volatile LONG g_lock = 0;
static const sh_audio_mixer_backend *g_be = NULL;
static mixer_voice   g_voices[SH_AUDIO_MIXER_MAX_VOICES];
static uint32_t      g_next_voice_id = 1;
static uint32_t      g_bus_2d_playing_id = 0;
static int           g_bus_2d_starting = 0;
static int           g_bus_2d_obj_reg = 0;
static uint32_t      g_temp_obj_seq = 0;

static void mixer_lock(void)
{
    while (InterlockedCompareExchange(&g_lock, 1, 0) != 0)
        YieldProcessor();
}

static void mixer_unlock(void)
{
    InterlockedExchange(&g_lock, 0);
}

static float clamp_unit(float v)
{
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

static float sanitize_volume(float vol)
{
    if (!(vol == vol) || vol < 0.0f) return 0.0f;
    if (vol > 4.0f) return 4.0f;
    return vol;
}

static float sanitize_pitch(float pitch)
{
    if (!(pitch == pitch) || pitch <= 0.0f) return 1.0f;
    if (pitch < 0.1f) return 0.1f;
    if (pitch > 4.0f) return 4.0f;
    return pitch;
}

void sh_audio_mixer_set_backend(const sh_audio_mixer_backend *backend)
{
    mixer_lock();
    g_be = backend;
    mixer_unlock();
}

void sh_audio_mixer_reclaim(void)
{
    float *to_free[SH_AUDIO_MIXER_MAX_VOICES];
    uint64_t objs[SH_AUDIO_MIXER_MAX_VOICES];
    int nfree = 0, nobjs = 0, i;
    const sh_audio_mixer_backend *be;

    mixer_lock();
    be = g_be;
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].state == VOICE_DONE) {
            if (g_voices[i].samples) to_free[nfree++] = g_voices[i].samples;
            if (g_voices[i].temp_game_obj) objs[nobjs++] = g_voices[i].temp_game_obj;
            memset(&g_voices[i], 0, sizeof g_voices[i]);
        }
    }
    mixer_unlock();

    for (i = 0; i < nfree; i++) free(to_free[i]);
    if (be && be->unregister_obj) {
        for (i = 0; i < nobjs; i++) be->unregister_obj(objs[i]);
    }
}

uint32_t sh_audio_mixer_play_pcm_take(float *samples, uint32_t frame_count,
                                      uint32_t sample_rate, uint16_t channels,
                                      const sh_audio_play_opts *opts)
{
    static const float k_def_fwd[3] = { 1.0f, 0.0f, 0.0f };
    static const float k_def_up[3]  = { 0.0f, 0.0f, 1.0f };
    const sh_audio_mixer_backend *be;
    sh_audio_play_opts local_opts;
    int slot = -1, i;
    int need_2d_bus = 0;
    uint32_t voice_id = 0;
    uint64_t target_obj = 0xFFFFFFFFFFFFFFFFULL;
    uint64_t temp_obj = 0;
    uint32_t pid = 0;

    if (!samples || frame_count == 0 ||
        sample_rate < SH_AUDIO_DECODE_MIN_RATE || sample_rate > SH_AUDIO_DECODE_MAX_RATE ||
        (channels != 1 && channels != 2)) {
        free(samples);
        return 0;
    }

    if (opts) {
        local_opts = *opts;
    } else {
        memset(&local_opts, 0, sizeof local_opts);
        local_opts.volume = 1.0f;
        local_opts.pitch = 1.0f;
    }
    if (!(local_opts.seek >= 0 && local_opts.seek * sample_rate < frame_count)) {
        free(samples);
        return 0;
    }
    local_opts.volume = sanitize_volume(local_opts.volume);
    local_opts.pitch = sanitize_pitch(local_opts.pitch);

    /* Reclaim any finished slots on the main thread before allocating. */
    sh_audio_mixer_reclaim();

    mixer_lock();
    be = g_be;
    mixer_unlock();

    if (!be || !be->post_event) {
        free(samples);
        return 0;
    }
    if (be->ensure_ready && !be->ensure_ready()) {
        free(samples);
        return 0;
    }

    /* For 3D voices, prepare Wwise game object and position outside the spinlock. */
    if (local_opts.is_3d) {
        if (local_opts.game_obj != 0) {
            target_obj = local_opts.game_obj;
            if (local_opts.has_pos && be->set_position)
                be->set_position(target_obj, local_opts.pos, k_def_fwd, k_def_up);
        } else {
            if (!be->register_obj || !be->set_position) {
                free(samples);
                return 0;
            }
            temp_obj = SH_AUDIO_MIXER_TEMP_OBJ_BASE + (uint64_t)(InterlockedIncrement((volatile LONG *)&g_temp_obj_seq) & 0xFFFFu);
            if (!be->register_obj(temp_obj, 1u)) {
                free(samples);
                return 0;
            }
            be->set_position(temp_obj, local_opts.pos, k_def_fwd, k_def_up);
            target_obj = temp_obj;
        }
    }

    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].state == VOICE_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        mixer_unlock();
        if (temp_obj && be->unregister_obj) be->unregister_obj(temp_obj);
        free(samples);
        return 0;
    }

    voice_id = g_next_voice_id++;
    if (g_next_voice_id == 0) g_next_voice_id = 1;

    memset(&g_voices[slot], 0, sizeof g_voices[slot]);
    g_voices[slot].voice_id = voice_id;
    g_voices[slot].temp_game_obj = temp_obj;
    g_voices[slot].samples = samples;
    g_voices[slot].frame_count = frame_count;
    g_voices[slot].sample_rate = sample_rate;
    g_voices[slot].channels = channels;
    g_voices[slot].is_3d = local_opts.is_3d ? 1u : 0u;
    g_voices[slot].loop = local_opts.loop ? 1u : 0u;
    g_voices[slot].volume = local_opts.volume;
    g_voices[slot].pitch = local_opts.pitch;
    g_voices[slot].pos = local_opts.seek * sample_rate;

    if (local_opts.is_3d) {
        g_voices[slot].state = VOICE_PENDING;
    } else {
        g_voices[slot].state = VOICE_PLAYING;
        if (g_bus_2d_playing_id == 0 && !g_bus_2d_starting) {
            g_bus_2d_starting = 1;
            need_2d_bus = 1;
        }
    }
    mixer_unlock();

    if (local_opts.is_3d) {
        pid = be->post_event(SH_AUDIO_EVENT_PCM_3D, target_obj);
        mixer_lock();
        if (pid != 0 && g_voices[slot].voice_id == voice_id && g_voices[slot].state == VOICE_PENDING) {
            g_voices[slot].playing_id = pid;
            g_voices[slot].state = VOICE_PLAYING;
            mixer_unlock();
            return voice_id;
        }
        /* PostEvent failed or reset raced in: clean up the slot. */
        if (g_voices[slot].voice_id == voice_id) {
            float *buf = g_voices[slot].samples;
            uint64_t tobj = g_voices[slot].temp_game_obj;
            memset(&g_voices[slot], 0, sizeof g_voices[slot]);
            mixer_unlock();
            if (pid != 0 && be->stop_playing) be->stop_playing(pid, 0);
            if (tobj && be->unregister_obj) be->unregister_obj(tobj);
            free(buf);
            return 0;
        }
        mixer_unlock();
        if (pid != 0 && be->stop_playing) be->stop_playing(pid, 0);
        return 0;
    }

    if (need_2d_bus) {
        int reg_ok = 1;
        int did_reg = 0;
        if (be->register_obj) {
            reg_ok = be->register_obj(SH_AUDIO_MIXER_2D_OBJ, 1u);
            did_reg = reg_ok ? 1 : 0;
        }
        pid = reg_ok ? be->post_event(SH_AUDIO_EVENT_PCM_2D, SH_AUDIO_MIXER_2D_OBJ) : 0;
        mixer_lock();
        if (did_reg) g_bus_2d_obj_reg = 1;
        g_bus_2d_starting = 0;
        if (pid != 0 && g_voices[slot].voice_id == voice_id) {
            g_bus_2d_playing_id = pid;
            mixer_unlock();
            return voice_id;
        }
        /* Failed to open 2D bus or stop/reset raced in: roll back cleanly. */
        if (g_voices[slot].voice_id == voice_id) {
            float *buf = g_voices[slot].samples;
            memset(&g_voices[slot], 0, sizeof g_voices[slot]);
            mixer_unlock();
            if (pid != 0 && be->stop_playing) be->stop_playing(pid, 0);
            free(buf);
            return 0;
        }
        mixer_unlock();
        if (pid != 0 && be->stop_playing) be->stop_playing(pid, 0);
        return 0;
    }

    return voice_id;
}

uint32_t sh_audio_mixer_play_pcm(const float *samples, uint32_t frame_count,
                                 uint32_t sample_rate, uint16_t channels,
                                 const sh_audio_play_opts *opts)
{
    size_t total;
    float *copy;
    if (!samples || frame_count == 0 || (channels != 1 && channels != 2)) return 0;
    if (frame_count > SH_AUDIO_DECODE_MAX_FRAMES) return 0;
    total = (size_t)frame_count * (size_t)channels;
    copy = (float *)malloc(total * sizeof(float));
    if (!copy) return 0;
    memcpy(copy, samples, total * sizeof(float));
    return sh_audio_mixer_play_pcm_take(copy, frame_count, sample_rate, channels, opts);
}

int sh_audio_mixer_stop_voice(uint32_t voice_id, int fade_ms)
{
    const sh_audio_mixer_backend *be;
    uint32_t stop_pid = 0;
    uint64_t unreg_obj = 0;
    float *free_buf = NULL;
    int found = 0, i;

    if (!voice_id) return 0;
    if (fade_ms < 0) fade_ms = 0;

    mixer_lock();
    be = g_be;
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        mixer_voice *v = &g_voices[i];
        if (v->voice_id != voice_id || (v->state != VOICE_PLAYING && v->state != VOICE_FADING && v->state != VOICE_PENDING))
            continue;
        found = 1;
        if (fade_ms > 0 && v->state != VOICE_PENDING) {
            uint32_t frames = (uint32_t)((double)fade_ms * ((double)SH_AUDIO_MIXER_RATE / 1000.0));
            if (frames < 1u) frames = 1u;
            v->fade_total = frames;
            v->fade_remaining = frames;
            v->state = VOICE_FADING;
        } else {
            stop_pid = v->playing_id;
            unreg_obj = v->temp_game_obj;
            free_buf = v->samples;
            memset(v, 0, sizeof *v);
        }
        break;
    }
    mixer_unlock();

    if (stop_pid && be && be->stop_playing) be->stop_playing(stop_pid, 0);
    if (unreg_obj && be && be->unregister_obj) be->unregister_obj(unreg_obj);
    free(free_buf);
    return found;
}

void sh_audio_mixer_stop_all(int fade_ms)
{
    const sh_audio_mixer_backend *be;
    uint32_t pids[SH_AUDIO_MIXER_MAX_VOICES + 1];
    uint64_t objs[SH_AUDIO_MIXER_MAX_VOICES + 1];
    float *bufs[SH_AUDIO_MIXER_MAX_VOICES];
    int npids = 0, nobjs = 0, nbufs = 0, i;

    if (fade_ms < 0) fade_ms = 0;

    mixer_lock();
    be = g_be;
    if (fade_ms > 0) {
        uint32_t frames = (uint32_t)((double)fade_ms * ((double)SH_AUDIO_MIXER_RATE / 1000.0));
        if (frames < 1u) frames = 1u;
        for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
            if (g_voices[i].state == VOICE_PLAYING) {
                g_voices[i].fade_total = frames;
                g_voices[i].fade_remaining = frames;
                g_voices[i].state = VOICE_FADING;
            }
        }
        mixer_unlock();
        return;
    }
    if (g_bus_2d_playing_id) {
        pids[npids++] = g_bus_2d_playing_id;
        g_bus_2d_playing_id = 0;
    }
    if (g_bus_2d_obj_reg) {
        objs[nobjs++] = SH_AUDIO_MIXER_2D_OBJ;
        g_bus_2d_obj_reg = 0;
    }
    g_bus_2d_starting = 0;
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].state != VOICE_FREE) {
            if (g_voices[i].playing_id) pids[npids++] = g_voices[i].playing_id;
            if (g_voices[i].temp_game_obj) objs[nobjs++] = g_voices[i].temp_game_obj;
            if (g_voices[i].samples) bufs[nbufs++] = g_voices[i].samples;
            memset(&g_voices[i], 0, sizeof g_voices[i]);
        }
    }
    mixer_unlock();

    if (be && be->stop_playing) {
        for (i = 0; i < npids; i++) be->stop_playing(pids[i], 0);
    }
    if (be && be->unregister_obj) {
        for (i = 0; i < nobjs; i++) be->unregister_obj(objs[i]);
    }
    for (i = 0; i < nbufs; i++) free(bufs[i]);
}

void sh_audio_mixer_reset(void)
{
    sh_audio_mixer_stop_all(0);
}

int sh_audio_mixer_set_volume(uint32_t voice_id, float volume)
{
    int i, ok = 0;
    if (!voice_id) return 0;
    volume = sanitize_volume(volume);
    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].voice_id == voice_id &&
            (g_voices[i].state == VOICE_PLAYING || g_voices[i].state == VOICE_FADING || g_voices[i].state == VOICE_PENDING)) {
            g_voices[i].volume = volume;
            ok = 1;
            break;
        }
    }
    mixer_unlock();
    return ok;
}

int sh_audio_mixer_set_pitch(uint32_t voice_id, float pitch)
{
    int i, ok = 0;
    if (!voice_id) return 0;
    pitch = sanitize_pitch(pitch);
    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].voice_id == voice_id &&
            (g_voices[i].state == VOICE_PLAYING || g_voices[i].state == VOICE_FADING || g_voices[i].state == VOICE_PENDING)) {
            g_voices[i].pitch = pitch;
            ok = 1;
            break;
        }
    }
    mixer_unlock();
    return ok;
}

int sh_audio_mixer_set_voice_position(uint32_t voice_id, const float pos[3])
{
    static const float k_def_fwd[3] = { 1.0f, 0.0f, 0.0f };
    static const float k_def_up[3]  = { 0.0f, 0.0f, 1.0f };
    const sh_audio_mixer_backend *be;
    uint64_t obj = 0;
    int i;
    if (!voice_id || !pos) return 0;
    mixer_lock();
    be = g_be;
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].voice_id == voice_id &&
            g_voices[i].is_3d &&
            (g_voices[i].state == VOICE_PLAYING || g_voices[i].state == VOICE_FADING || g_voices[i].state == VOICE_PENDING)) {
            obj = g_voices[i].temp_game_obj;
            break;
        }
    }
    mixer_unlock();
    if (!obj || !be || !be->set_position) return 0;
    return be->set_position(obj, pos, k_def_fwd, k_def_up);
}

int sh_audio_mixer_voice_state(uint32_t id, double seek, sh_audio_voice_state *out)
{
    int i, ok = 0;
    if (!id || !out) return 0;
    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        mixer_voice *v = g_voices + i;
        if (v->voice_id != id || v->state == VOICE_DONE || v->state == VOICE_FREE) continue;
        if (seek >= 0) {
            double pos = seek * v->sample_rate;
            if (!(pos < v->frame_count)) break;
            v->pos = pos;
            v->peak = 0;
        }
        out->time = v->pos / v->sample_rate;
        out->length = (double)v->frame_count / v->sample_rate;
        out->level = v->peak > 1 ? 1 : v->peak;
        out->volume = v->volume;
        out->pitch = v->pitch;
        out->loop = v->loop;
        ok = 1;
        break;
    }
    mixer_unlock();
    return ok;
}

int sh_audio_mixer_is_playing(uint32_t voice_id)
{
    int i, playing = 0;
    if (!voice_id) return 0;
    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].voice_id == voice_id &&
            (g_voices[i].state == VOICE_PLAYING || g_voices[i].state == VOICE_FADING || g_voices[i].state == VOICE_PENDING)) {
            playing = 1;
            break;
        }
    }
    mixer_unlock();
    return playing;
}

int sh_audio_mixer_active_count(void)
{
    int i, count = 0;
    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].state == VOICE_PLAYING || g_voices[i].state == VOICE_FADING || g_voices[i].state == VOICE_PENDING)
            count++;
    }
    mixer_unlock();
    return count;
}

uint32_t sh_audio_mixer_voice_playing_id(uint32_t voice_id)
{
    int i;
    uint32_t pid = 0;
    if (!voice_id) return 0;
    mixer_lock();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        if (g_voices[i].voice_id == voice_id && g_voices[i].state != VOICE_FREE) {
            pid = g_voices[i].is_3d ? g_voices[i].playing_id : g_bus_2d_playing_id;
            break;
        }
    }
    mixer_unlock();
    return pid;
}

uint32_t sh_audio_mixer_bus_2d_playing_id(void)
{
    uint32_t pid;
    mixer_lock();
    pid = g_bus_2d_playing_id;
    mixer_unlock();
    return pid;
}

/* Mix one voice additively into planar float buffers out_l (and optionally out_r).
 * Returns the number of output frames written before reaching end-of-stream (<= max_frames).
 * Transitions v->state to VOICE_DONE if the voice completed during this quantum. */
static uint16_t mix_voice_into(mixer_voice *v, float *out_l, float *out_r, uint16_t max_frames)
{
    double step = ((double)v->sample_rate / (double)SH_AUDIO_MIXER_RATE) * (double)v->pitch;
    uint32_t nframes = v->frame_count;
    const float *src = v->samples;
    uint16_t src_ch = v->channels;
    uint16_t i;

    v->peak = 0;
    if (!src || nframes == 0) {
        v->state = VOICE_DONE;
        return 0;
    }

    for (i = 0; i < max_frames; i++) {
        uint32_t idx0, idx1;
        float frac, gain, sl, sr;

        if (v->state == VOICE_FADING) {
            if (v->fade_remaining == 0) {
                v->state = VOICE_DONE;
                return i;
            }
            gain = v->volume * ((float)v->fade_remaining / (float)v->fade_total);
            v->fade_remaining--;
        } else {
            gain = v->volume;
        }

        if (v->loop) {
            while (v->pos >= (double)nframes) v->pos -= (double)nframes;
        } else if (v->pos >= (double)nframes) {
            v->state = VOICE_DONE;
            return i;
        }

        idx0 = (uint32_t)v->pos;
        if (idx0 >= nframes) {
            if (v->loop) idx0 %= nframes;
            else { v->state = VOICE_DONE; return i; }
        }
        frac = (float)(v->pos - (double)idx0);
        idx1 = idx0 + 1u;
        if (idx1 >= nframes)
            idx1 = v->loop ? 0u : idx0;

        if (src_ch == 1) {
            float s = src[idx0] + (src[idx1] - src[idx0]) * frac;
            sl = s * gain;
            sr = sl;
        } else {
            float l0 = src[idx0 * 2u];
            float r0 = src[idx0 * 2u + 1u];
            float l1 = src[idx1 * 2u];
            float r1 = src[idx1 * 2u + 1u];
            sl = (l0 + (l1 - l0) * frac) * gain;
            sr = (r0 + (r1 - r0) * frac) * gain;
        }

        if (fabsf(sl) > v->peak) v->peak = fabsf(sl);
        if (fabsf(sr) > v->peak) v->peak = fabsf(sr);
        if (out_r) {
            out_l[i] += sl;
            out_r[i] += sr;
        } else {
            out_l[i] += (src_ch == 2) ? (0.5f * (sl + sr)) : sl;
        }

        v->pos += step;
    }

    if (v->state == VOICE_FADING && v->fade_remaining == 0)
        v->state = VOICE_DONE;
    else if (!v->loop && v->pos >= (double)nframes)
        v->state = VOICE_DONE;

    return max_frames;
}

void sh_audio_mixer_ak_get_format(uint32_t playing_id, sh_ak_audio_format *io_fmt)
{
    int is_3d = 0, found = 0, i;
    if (!io_fmt) return;

    mixer_lock();
    if (playing_id != 0 && playing_id == g_bus_2d_playing_id) {
        is_3d = 0;
        found = 1;
    } else if (playing_id != 0) {
        for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
            if (g_voices[i].is_3d && g_voices[i].playing_id == playing_id &&
                g_voices[i].state != VOICE_FREE) {
                is_3d = 1;
                found = 1;
                break;
            }
        }
    }
    if (!found) {
        /* Handle rare startup race where GetFormat runs before PostEvent returns:
         * if a 2D bus is starting, choose stereo; else if a 3D voice is pending, choose mono. */
        if (g_bus_2d_starting) {
            is_3d = 0;
        } else {
            for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
                if (g_voices[i].is_3d && g_voices[i].state == VOICE_PENDING) {
                    is_3d = 1;
                    break;
                }
            }
        }
    }
    mixer_unlock();

    io_fmt->uSampleRate = SH_AUDIO_MIXER_RATE;
    if (is_3d) {
        io_fmt->channelConfig = SH_AK_CHCFG_MONO;
        io_fmt->uFormatWord = SH_AK_FMT_FLOAT32_MONO;
    } else {
        io_fmt->channelConfig = SH_AK_CHCFG_STEREO;
        io_fmt->uFormatWord = SH_AK_FMT_FLOAT32_STEREO;
    }
}

float sh_audio_mixer_ak_get_gain(uint32_t playing_id)
{
    (void)playing_id;
    return 1.0f;
}

void sh_audio_mixer_ak_execute(uint32_t playing_id, sh_ak_audio_buffer *io_buf)
{
    uint16_t max_frames;
    uint8_t nch;
    float *ch0, *ch1;
    uint16_t i;

    if (!io_buf) return;
    max_frames = io_buf->uMaxFrames;
    nch = (uint8_t)(io_buf->channelConfig & 0xFFu);
    if (!io_buf->pData || max_frames == 0 || nch == 0) {
        io_buf->uValidFrames = 0;
        io_buf->eState = SH_AK_NO_MORE_DATA;
        return;
    }

    ch0 = (float *)io_buf->pData;
    ch1 = (nch >= 2) ? (ch0 + (size_t)max_frames) : NULL;

    mixer_lock();

    /* Case 1: Shared 2D stereo bus. */
    if (playing_id != 0 && playing_id == g_bus_2d_playing_id) {
        uint16_t max_written = 0;
        int still_active = 0;
        int idx;

        memset(ch0, 0, (size_t)max_frames * sizeof(float));
        if (ch1) memset(ch1, 0, (size_t)max_frames * sizeof(float));

        for (idx = 0; idx < SH_AUDIO_MIXER_MAX_VOICES; idx++) {
            mixer_voice *v = &g_voices[idx];
            if (v->is_3d || (v->state != VOICE_PLAYING && v->state != VOICE_FADING))
                continue;
            {
                uint16_t w = mix_voice_into(v, ch0, ch1, max_frames);
                if (w > max_written) max_written = w;
                if (v->state == VOICE_PLAYING || v->state == VOICE_FADING)
                    still_active = 1;
            }
        }

        for (i = 0; i < max_written; i++) ch0[i] = clamp_unit(ch0[i]);
        if (ch1) {
            for (i = 0; i < max_written; i++) ch1[i] = clamp_unit(ch1[i]);
        }

        if (still_active) {
            io_buf->uValidFrames = max_frames;
            io_buf->eState = SH_AK_DATA_READY;
        } else {
            io_buf->uValidFrames = max_written;
            io_buf->eState = SH_AK_NO_MORE_DATA;
            g_bus_2d_playing_id = 0;
        }
        mixer_unlock();
        return;
    }

    /* Case 2: Dedicated 3D voice matched by AkPlayingID. */
    if (playing_id != 0) {
        int idx;
        for (idx = 0; idx < SH_AUDIO_MIXER_MAX_VOICES; idx++) {
            mixer_voice *v = &g_voices[idx];
            if (!v->is_3d || v->playing_id != playing_id) continue;
            if (v->state != VOICE_PLAYING && v->state != VOICE_FADING) {
                io_buf->uValidFrames = 0;
                io_buf->eState = SH_AK_NO_MORE_DATA;
                mixer_unlock();
                return;
            }
            memset(ch0, 0, (size_t)max_frames * sizeof(float));
            if (ch1) memset(ch1, 0, (size_t)max_frames * sizeof(float));
            {
                uint16_t w = mix_voice_into(v, ch0, ch1, max_frames);
                for (i = 0; i < w; i++) ch0[i] = clamp_unit(ch0[i]);
                if (ch1) {
                    for (i = 0; i < w; i++) ch1[i] = clamp_unit(ch1[i]);
                }
                io_buf->uValidFrames = w;
                io_buf->eState = (v->state == VOICE_PLAYING || v->state == VOICE_FADING)
                    ? SH_AK_DATA_READY : SH_AK_NO_MORE_DATA;
            }
            mixer_unlock();
            return;
        }
    }

    /* Case 3: Startup race (PostEvent in flight before playing_id is recorded) -> brief silence. */
    {
        int pending = g_bus_2d_starting;
        int idx;
        for (idx = 0; !pending && idx < SH_AUDIO_MIXER_MAX_VOICES; idx++) {
            if (g_voices[idx].state == VOICE_PENDING) pending = 1;
        }
        mixer_unlock();
        if (pending) {
            memset(ch0, 0, (size_t)max_frames * sizeof(float));
            if (ch1) memset(ch1, 0, (size_t)max_frames * sizeof(float));
            io_buf->uValidFrames = max_frames;
            io_buf->eState = SH_AK_DATA_READY;
            return;
        }
    }

    /* Unknown / torn-down voice: terminate cleanly. */
    io_buf->uValidFrames = 0;
    io_buf->eState = SH_AK_NO_MORE_DATA;
}
