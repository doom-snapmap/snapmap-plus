/* audio_mixer_test.c -- Comprehensive native unit tests for:
 *   1. Plain .wav RIFF/WAVE decoder (8/16/24/32 PCM, 32-bit IEEE float, EXTENSIBLE,
 *      mono/stereo, JUNK/LIST/odd-pad chunks, malformed/truncated/OggS refusal)
 *   2. Synthesized DOOM 2016 Wwise v113 system soundbank (BKHD v113, HIRC walk to EOF,
 *      FNV-1 event hashes play_sh_pcm_2d / play_sh_pcm_3d, AkAudioInput 0x00C80002)
 *   3. Real-time AkAudioInput software mixer (multi-voice 2D stereo bus mixing,
 *      22050/44100 -> 48000 linear resampling + pitch, looping, fade-out, playingID
 *      multiplexing across 2D & 3D voices, AK_NoMoreData completion, live volume update,
 *      and map_end reset teardown)
 *   4. End-to-end Lua audio.play_wav / stop_voice / set_voice_volume / is_voice_playing /
 *      stop_all_voices and map_end teardown. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_decode.h"
#include "audio_sysbank.h"
#include "audio_mixer.h"
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/audio/script_api_audio.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)
#define APPROX(a, b, eps) (fabs((double)(a) - (double)(b)) <= (eps))

/* ============================================================ WAV builder helper */

typedef struct wav_buf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} wav_buf;

static void wb_push(wav_buf *b, const void *p, size_t n)
{
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 512;
        while (ncap < b->len + n) ncap *= 2;
        b->data = (uint8_t *)realloc(b->data, ncap);
        b->cap = ncap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

static void wb_u16(wav_buf *b, uint16_t v)
{
    uint8_t t[2];
    t[0] = (uint8_t)(v & 0xFFu);
    t[1] = (uint8_t)((v >> 8) & 0xFFu);
    wb_push(b, t, 2);
}

static void wb_u32(wav_buf *b, uint32_t v)
{
    uint8_t t[4];
    t[0] = (uint8_t)(v & 0xFFu);
    t[1] = (uint8_t)((v >> 8) & 0xFFu);
    t[2] = (uint8_t)((v >> 16) & 0xFFu);
    t[3] = (uint8_t)((v >> 24) & 0xFFu);
    wb_push(b, t, 4);
}

static void wb_chunk(wav_buf *b, const char tag[4], const void *payload, uint32_t sz)
{
    wb_push(b, tag, 4);
    wb_u32(b, sz);
    if (sz) wb_push(b, payload, sz);
    if (sz & 1u) {
        uint8_t z = 0;
        wb_push(b, &z, 1);
    }
}

static void wb_finish_riff(wav_buf *b)
{
    uint32_t rsz = (uint32_t)(b->len - 8);
    b->data[4] = (uint8_t)(rsz & 0xFFu);
    b->data[5] = (uint8_t)((rsz >> 8) & 0xFFu);
    b->data[6] = (uint8_t)((rsz >> 16) & 0xFFu);
    b->data[7] = (uint8_t)((rsz >> 24) & 0xFFu);
}

static uint8_t *make_wav(uint16_t fmt_tag, uint16_t ch, uint32_t rate, uint16_t bits,
                         const void *payload, uint32_t payload_sz, int add_junk, size_t *out_len)
{
    wav_buf b = {0};
    wav_buf fmt = {0};
    uint16_t block_align = (uint16_t)(ch * (bits / 8u));
    uint32_t byte_rate = rate * block_align;

    wb_push(&b, "RIFF\0\0\0\0WAVE", 12);
    if (add_junk) {
        const char junk[7] = "JUNKODD"; /* odd size tests RIFF 2-byte word alignment pad */
        const char list[8] = "INFOtest";
        wb_chunk(&b, "JUNK", junk, sizeof junk);
        wb_chunk(&b, "LIST", list, sizeof list);
    }

    wb_u16(&fmt, fmt_tag);
    wb_u16(&fmt, ch);
    wb_u32(&fmt, rate);
    wb_u32(&fmt, byte_rate);
    wb_u16(&fmt, block_align);
    wb_u16(&fmt, bits);
    if (fmt_tag == 0xFFFEu) {
        static const uint8_t guid_tail[14] = {
            0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
            0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        wb_u16(&fmt, 22);
        wb_u16(&fmt, bits);
        wb_u32(&fmt, ch == 1 ? 4u : 3u);
        wb_u16(&fmt, bits == 32 ? 3u : 1u);
        wb_push(&fmt, guid_tail, sizeof guid_tail);
    }
    wb_chunk(&b, "fmt ", fmt.data, (uint32_t)fmt.len);
    free(fmt.data);

    if (add_junk) {
        uint32_t fact_n = payload_sz / block_align;
        wb_chunk(&b, "fact", &fact_n, 4);
    }
    wb_chunk(&b, "data", payload, payload_sz);
    wb_finish_riff(&b);
    *out_len = b.len;
    return b.data;
}

/* ============================================================ 1. WAV Decoder Tests */

static void test_wav_decoder(void)
{
    sh_audio_pcm pcm;
    size_t len = 0;
    uint8_t *w;

    /* 1a. 8-bit unsigned PCM mono */
    {
        uint8_t s8[4] = { 0, 128, 192, 255 };
        w = make_wav(1, 1, 22050, 8, s8, sizeof s8, 1, &len);
        CHECK(sh_audio_decode(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(pcm.channels == 1 && pcm.sample_rate == 22050 && pcm.frame_count == 4);
        CHECK(APPROX(pcm.samples[0], -1.0f, 1e-4));
        CHECK(APPROX(pcm.samples[1],  0.0f, 1e-4));
        CHECK(APPROX(pcm.samples[2],  0.5f, 1e-4));
        CHECK(APPROX(pcm.samples[3], 127.0f / 128.0f, 1e-4));
        sh_audio_pcm_free(&pcm);
        free(w);
    }

    /* 1b. 16-bit signed PCM stereo with JUNK/LIST/fact chunks */
    {
        int16_t s16[4] = { 16384, -16384, 32767, -32768 };
        w = make_wav(1, 2, 44100, 16, s16, sizeof s16, 1, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(pcm.channels == 2 && pcm.sample_rate == 44100 && pcm.frame_count == 2);
        CHECK(APPROX(pcm.samples[0],  0.5f, 1e-4));
        CHECK(APPROX(pcm.samples[1], -0.5f, 1e-4));
        CHECK(APPROX(pcm.samples[2], 32767.0f / 32768.0f, 1e-4));
        CHECK(APPROX(pcm.samples[3], -1.0f, 1e-4));
        sh_audio_pcm_free(&pcm);
        free(w);
    }

    /* 1c. 24-bit signed PCM mono (+0.5, -0.5, -1.0) */
    {
        uint8_t s24[9] = {
            0x00, 0x00, 0x40, /* +4194304 = +0.5 */
            0x00, 0x00, 0xC0, /* -4194304 = -0.5 */
            0x00, 0x00, 0x80  /* -8388608 = -1.0 */
        };
        w = make_wav(1, 1, 48000, 24, s24, sizeof s24, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(pcm.channels == 1 && pcm.sample_rate == 48000 && pcm.frame_count == 3);
        CHECK(APPROX(pcm.samples[0],  0.5f, 1e-5));
        CHECK(APPROX(pcm.samples[1], -0.5f, 1e-5));
        CHECK(APPROX(pcm.samples[2], -1.0f, 1e-5));
        sh_audio_pcm_free(&pcm);
        free(w);
    }

    /* 1d. 32-bit signed int PCM mono */
    {
        int32_t s32[2] = { 1073741824, -1073741824 };
        w = make_wav(1, 1, 48000, 32, s32, sizeof s32, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(pcm.frame_count == 2);
        CHECK(APPROX(pcm.samples[0],  0.5f, 1e-5));
        CHECK(APPROX(pcm.samples[1], -0.5f, 1e-5));
        sh_audio_pcm_free(&pcm);
        free(w);
    }

    /* 1e. 32-bit IEEE float stereo + NaN sanitization */
    {
        uint32_t raw_nan = 0x7FC00000u;
        float sf[4] = { 0.25f, -0.75f, 0.0f, 1.0f };
        memcpy(&sf[2], &raw_nan, 4);
        w = make_wav(3, 2, 48000, 32, sf, sizeof sf, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(pcm.channels == 2 && pcm.frame_count == 2);
        CHECK(APPROX(pcm.samples[0],  0.25f, 1e-6));
        CHECK(APPROX(pcm.samples[1], -0.75f, 1e-6));
        CHECK(pcm.samples[2] == 0.0f); /* NaN sanitized */
        CHECK(APPROX(pcm.samples[3],  1.0f, 1e-6));
        sh_audio_pcm_free(&pcm);
        free(w);
    }

    /* 1f. WAVE_FORMAT_EXTENSIBLE (16-bit PCM and 32-bit IEEE float) */
    {
        int16_t s16[2] = { 8192, -8192 };
        w = make_wav(0xFFFEu, 2, 48000, 16, s16, sizeof s16, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(APPROX(pcm.samples[0], 0.25f, 1e-4) && APPROX(pcm.samples[1], -0.25f, 1e-4));
        sh_audio_pcm_free(&pcm);
        free(w);

        float sf[2] = { 0.125f, -0.125f };
        w = make_wav(0xFFFEu, 2, 48000, 32, sf, sizeof sf, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_OK);
        CHECK(APPROX(pcm.samples[0], 0.125f, 1e-6) && APPROX(pcm.samples[1], -0.125f, 1e-6));
        sh_audio_pcm_free(&pcm);
        free(w);
    }

    /* 1g. Malformed / truncated / unsupported (.wav-only) refusals */
    {
        const uint8_t ogg[8] = { 'O', 'g', 'g', 'S', 0, 2, 0, 0 };
        const uint8_t flac[8] = { 'f', 'L', 'a', 'C', 0, 0, 0, 34 };
        const uint8_t avi[12] = { 'R', 'I', 'F', 'F', 4, 0, 0, 0, 'A', 'V', 'I', ' ' };
        const uint8_t bad[16] = "NOT_A_WAV_FILE!!";
        int16_t s16[4] = { 1, 2, 3, 4 };
        CHECK(sh_audio_decode(NULL, 0, &pcm) == SH_AUDIO_DECODE_ERR_INVALID);
        CHECK(sh_audio_decode(bad, 3, &pcm) == SH_AUDIO_DECODE_ERR_INVALID);
        CHECK(sh_audio_decode(bad, sizeof bad, &pcm) == SH_AUDIO_DECODE_ERR_UNSUPPORTED);
        CHECK(sh_audio_decode(ogg, sizeof ogg, &pcm) == SH_AUDIO_DECODE_ERR_UNSUPPORTED);
        CHECK(sh_audio_decode(flac, sizeof flac, &pcm) == SH_AUDIO_DECODE_ERR_UNSUPPORTED);
        CHECK(sh_audio_decode(avi, sizeof avi, &pcm) == SH_AUDIO_DECODE_ERR_UNSUPPORTED);
        CHECK(strstr(sh_audio_decode_reason(SH_AUDIO_DECODE_ERR_UNSUPPORTED), ".wav") != NULL);

        /* Truncated mid-data chunk */
        w = make_wav(1, 1, 48000, 16, s16, sizeof s16, 0, &len);
        CHECK(sh_audio_decode_wav(w, len - 3, &pcm) == SH_AUDIO_DECODE_ERR_INVALID);
        /* Truncated header */
        CHECK(sh_audio_decode_wav(w, 10, &pcm) == SH_AUDIO_DECODE_ERR_INVALID);
        free(w);

        /* Unsupported ADPCM format tag (2) */
        w = make_wav(2, 1, 48000, 16, s16, sizeof s16, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_ERR_UNSUPPORTED);
        free(w);

        /* Unsupported channel count (4) */
        w = make_wav(1, 4, 48000, 16, s16, sizeof s16, 0, &len);
        CHECK(sh_audio_decode_wav(w, len, &pcm) == SH_AUDIO_DECODE_ERR_UNSUPPORTED);
        free(w);
    }
    printf("  [wav_decoder] ok\n");
}

/* ============================================================ 2. Synthesized v113 .bnk Tests */

static uint32_t u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void test_sysbank_v113(void)
{
    size_t bnk_len = 0;
    const uint8_t *bnk = sh_audio_sysbank_bytes(&bnk_len);
    size_t off = 0;
    uint32_t bkhd_sz, hirc_sz, obj_count, i;
    int seen_fx = 0, seen_att = 0, seen_snd = 0, seen_act = 0, seen_ev = 0;
    int saw_ev_2d = 0, saw_ev_3d = 0;

    /* FNV-1 hash verification */
    CHECK(sh_audio_fnv1_32(SH_AUDIO_SYSBANK_STEM) == SH_AUDIO_SYSBANK_ID);
    CHECK(sh_audio_fnv1_32(SH_AUDIO_EVENT_NAME_2D) == SH_AUDIO_EVENT_PCM_2D);
    CHECK(sh_audio_fnv1_32(SH_AUDIO_EVENT_NAME_3D) == SH_AUDIO_EVENT_PCM_3D);
    CHECK(sh_audio_fnv1_32("PLAY_SH_PCM_2D") == SH_AUDIO_EVENT_PCM_2D); /* ASCII case folding */
    CHECK(sh_audio_fnv1_32("Master Audio Bus") == 3803692087u);
    CHECK(sh_audio_fnv1_32("World") == SH_AUDIO_SYSBANK_BUS_WORLD);

    /* BKHD chunk */
    CHECK(bnk != NULL && bnk_len == 356u);
    CHECK(memcmp(bnk + off, "BKHD", 4) == 0);
    bkhd_sz = u32_le(bnk + off + 4);
    CHECK(bkhd_sz == 32u);
    CHECK(u32_le(bnk + off + 8) == SH_AUDIO_SYSBANK_VERSION);
    CHECK(u32_le(bnk + off + 12) == SH_AUDIO_SYSBANK_ID);
    CHECK(u32_le(bnk + off + 24) == 0x2C1u);
    off += 8 + bkhd_sz;

    /* HIRC chunk */
    CHECK(off + 8 <= bnk_len);
    CHECK(memcmp(bnk + off, "HIRC", 4) == 0);
    hirc_sz = u32_le(bnk + off + 4);
    CHECK(off + 8 + hirc_sz == bnk_len); /* exact EOF */
    off += 8;

    obj_count = u32_le(bnk + off);
    CHECK(obj_count == 9u);
    off += 4;

    for (i = 0; i < obj_count; i++) {
        uint8_t kind = bnk[off];
        uint32_t sz = u32_le(bnk + off + 1);
        const uint8_t *body = bnk + off + 5;
        uint32_t oid = u32_le(body);
        CHECK(off + 5 + sz <= bnk_len);

        if (kind == 19) { /* FxCustom */
            CHECK(sz == 21u);
            CHECK(u32_le(body + 4) == SH_AUDIO_SYSBANK_PLUGIN_INPUT);
            CHECK(u32_le(body + 8) == 4u); /* paramSize = sizeof(float gain_dB) */
            seen_fx++;
        } else if (kind == 14) { /* Attenuation */
            CHECK(oid == SH_AUDIO_HIRC_ATT_3D);
            CHECK(body[4] == 0); /* cone disabled */
            seen_att++;
        } else if (kind == 2) { /* Sound */
            uint32_t plugin = u32_le(body + 4);
            uint32_t src_id = u32_le(body + 9);
            uint32_t ext_sz = u32_le(body + 18);
            CHECK(plugin == SH_AUDIO_SYSBANK_PLUGIN_INPUT);
            CHECK(body[8] == 0); /* streamType = 0 */
            CHECK(ext_sz == 0u);
            if (oid == SH_AUDIO_HIRC_SND_2D) {
                CHECK(src_id == SH_AUDIO_HIRC_FX_2D);
                CHECK(body[41] == 0xC0u); /* 2D positioning */
            } else {
                CHECK(oid == SH_AUDIO_HIRC_SND_3D);
                CHECK(src_id == SH_AUDIO_HIRC_FX_3D);
                CHECK(body[41] == 0xD9u && body[42] == 0x01u); /* 3D user-defined */
                CHECK(u32_le(body + 43) == SH_AUDIO_HIRC_ATT_3D);
            }
            seen_snd++;
        } else if (kind == 3) { /* Action Play */
            CHECK(sz == 18u);
            CHECK(u16_le(body + 4) == 0x0403u); /* ACTION_PLAY */
            CHECK(u32_le(body + 14) == SH_AUDIO_SYSBANK_ID);
            if (oid == SH_AUDIO_HIRC_ACT_2D) CHECK(u32_le(body + 6) == SH_AUDIO_HIRC_SND_2D);
            else CHECK(oid == SH_AUDIO_HIRC_ACT_3D && u32_le(body + 6) == SH_AUDIO_HIRC_SND_3D);
            seen_act++;
        } else if (kind == 4) { /* Event */
            CHECK(sz == 12u && u32_le(body + 4) == 1u);
            if (oid == SH_AUDIO_EVENT_PCM_2D) {
                CHECK(u32_le(body + 8) == SH_AUDIO_HIRC_ACT_2D);
                saw_ev_2d = 1;
            } else if (oid == SH_AUDIO_EVENT_PCM_3D) {
                CHECK(u32_le(body + 8) == SH_AUDIO_HIRC_ACT_3D);
                saw_ev_3d = 1;
            }
            seen_ev++;
        }
        off += 5 + sz;
    }

    CHECK(off == bnk_len);
    CHECK(seen_fx == 2 && seen_att == 1 && seen_snd == 2 && seen_act == 2 && seen_ev == 2);
    CHECK(saw_ev_2d && saw_ev_3d);
    printf("  [sysbank_v113] ok (356 bytes, 9 HIRC objects)\n");
}

/* ============================================================ 3. Mixer Unit Tests */

static uint32_t g_fake_pid = 500;
static int      g_fake_ready_calls = 0;
static int      g_fake_post_2d = 0;
static int      g_fake_post_3d = 0;
static int      g_fake_stops = 0;
static int      g_fake_reg_objs = 0;
static int      g_fake_unreg_objs = 0;
static uint64_t g_fake_last_obj = 0;
static float    g_fake_last_wwise_pos[9];

static void fake_be_reset(void)
{
    g_fake_pid = 500;
    g_fake_ready_calls = 0;
    g_fake_post_2d = 0;
    g_fake_post_3d = 0;
    g_fake_stops = 0;
    g_fake_reg_objs = 0;
    g_fake_unreg_objs = 0;
    g_fake_last_obj = 0;
    memset(g_fake_last_wwise_pos, 0, sizeof g_fake_last_wwise_pos);
}

static int f_ensure_ready(void) { g_fake_ready_calls++; return 1; }

static uint32_t f_post_event(uint32_t ev_id, uint64_t obj)
{
    g_fake_last_obj = obj;
    if (ev_id == SH_AUDIO_EVENT_PCM_2D) g_fake_post_2d++;
    else if (ev_id == SH_AUDIO_EVENT_PCM_3D) g_fake_post_3d++;
    return ++g_fake_pid;
}

static int f_stop_playing(uint32_t pid, int fade_ms)
{
    (void)pid; (void)fade_ms;
    g_fake_stops++;
    return 1;
}

static int f_reg_obj(uint64_t obj, uint32_t flags)
{
    (void)flags;
    g_fake_reg_objs++;
    g_fake_last_obj = obj;
    return obj != 0;
}

static int f_unreg_obj(uint64_t obj)
{
    (void)obj;
    g_fake_unreg_objs++;
    return 1;
}

static int f_set_pos(uint64_t obj, const float pos[3], const float fwd[3], const float up[3])
{
    (void)obj;
    sh_script_audio_to_wwise_pos(pos, fwd, up, g_fake_last_wwise_pos);
    return 1;
}

static const sh_audio_mixer_backend k_fake_be = {
    f_ensure_ready, f_post_event, f_stop_playing, f_reg_obj, f_unreg_obj, f_set_pos
};

static void test_mixer_core(void)
{
    float buf_data[2 * 512];
    sh_ak_audio_buffer ab;
    sh_ak_audio_format af;

    sh_audio_mixer_set_backend(&k_fake_be);

    /* 3a. Multi-voice additive 2D stereo mixing + volume + clamping + AK_NoMoreData */
    fake_be_reset();
    sh_audio_mixer_reset();
    {
        float s1[128], s2[256];
        sh_audio_play_opts o1, o2;
        uint32_t v1, v2, bus_pid;
        int i;

        for (i = 0; i < 128; i++) s1[i] = 0.4f;  /* mono 48kHz, 128 frames */
        for (i = 0; i < 128; i++) { s2[i * 2] = 0.3f; s2[i * 2 + 1] = 0.8f; } /* stereo 48kHz, 128 frames */
        memset(&o1, 0, sizeof o1); o1.volume = 1.0f; o1.pitch = 1.0f;
        memset(&o2, 0, sizeof o2); o2.volume = 1.0f; o2.pitch = 1.0f;

        v1 = sh_audio_mixer_play_pcm(s1, 128, 48000, 1, &o1);
        v2 = sh_audio_mixer_play_pcm(s2, 128, 48000, 2, &o2);
        CHECK(v1 != 0 && v2 != 0 && v1 != v2);
        CHECK(g_fake_post_2d == 1); /* shared 2D bus opened once! */
        CHECK(sh_audio_mixer_active_count() == 2);

        bus_pid = sh_audio_mixer_bus_2d_playing_id();
        CHECK(bus_pid != 0);
        memset(&af, 0, sizeof af);
        sh_audio_mixer_ak_get_format(bus_pid, &af);
        CHECK(af.uSampleRate == 48000u && af.channelConfig == SH_AK_CHCFG_STEREO && af.uFormatWord == SH_AK_FMT_FLOAT32_STEREO);
        CHECK(APPROX(sh_audio_mixer_ak_get_gain(bus_pid), 1.0f, 1e-6));

        /* Render first 64 frames: L = 0.4 + 0.3 = 0.7, R = clamp(0.4 + 0.8) = 1.0 */
        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 64;
        sh_audio_mixer_ak_execute(bus_pid, &ab);
        CHECK(ab.eState == SH_AK_DATA_READY && ab.uValidFrames == 64);
        CHECK(APPROX(buf_data[0], 0.7f, 1e-5) && APPROX(buf_data[63], 0.7f, 1e-5));
        CHECK(APPROX(buf_data[64 + 0], 1.0f, 1e-5) && APPROX(buf_data[64 + 63], 1.0f, 1e-5));

        /* Update v1 volume to 0.25 live, render remaining 64 frames -> L = 0.1 + 0.3 = 0.4, R = 0.1 + 0.8 = 0.9 */
        CHECK(sh_audio_mixer_set_volume(v1, 0.25f) == 1);
        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 128;
        sh_audio_mixer_ak_execute(bus_pid, &ab);
        CHECK(ab.eState == SH_AK_NO_MORE_DATA && ab.uValidFrames == 64);
        CHECK(APPROX(buf_data[0], 0.4f, 1e-5) && APPROX(buf_data[128 + 0], 0.9f, 1e-5));
        CHECK(sh_audio_mixer_is_playing(v1) == 0 && sh_audio_mixer_is_playing(v2) == 0);
        CHECK(sh_audio_mixer_bus_2d_playing_id() == 0);
        sh_audio_mixer_reclaim();
        CHECK(sh_audio_mixer_active_count() == 0);
    }

    /* 3b. Sample-rate linear interpolation resampling (22050 -> 48000, 44100 -> 48000) & pitch */
    fake_be_reset();
    sh_audio_mixer_reset();
    {
        /* Linear ramp from 0.0 to 1.0 over 101 samples at 22050 Hz */
        float ramp[101];
        sh_audio_play_opts o;
        uint32_t v, pid;
        int i;
        for (i = 0; i < 101; i++) ramp[i] = (float)i / 100.0f;
        memset(&o, 0, sizeof o); o.volume = 1.0f; o.pitch = 1.0f;

        v = sh_audio_mixer_play_pcm(ramp, 101, 22050, 1, &o);
        pid = sh_audio_mixer_bus_2d_playing_id();
        CHECK(v != 0 && pid != 0);

        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 512;
        sh_audio_mixer_ak_execute(pid, &ab);
        /* Expected frames: ceil(101 * 48000 / 22050) = 220 frames */
        CHECK(ab.eState == SH_AK_NO_MORE_DATA);
        CHECK(ab.uValidFrames >= 219 && ab.uValidFrames <= 221);
        /* Frame 0 == 0.0; frame 100 corresponds to source pos = 100 * 22050/48000 = 45.9375 -> ~0.459375 */
        CHECK(APPROX(buf_data[0], 0.0f, 1e-5));
        CHECK(APPROX(buf_data[100], 45.9375f / 100.0f, 1e-3));
        sh_audio_mixer_reclaim();

        /* 44100 -> 48000 with pitch = 2.0: effective step = 2 * 44100/48000 = 1.8375 */
        o.pitch = 2.0f;
        v = sh_audio_mixer_play_pcm(ramp, 101, 44100, 1, &o);
        pid = sh_audio_mixer_bus_2d_playing_id();
        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 512;
        sh_audio_mixer_ak_execute(pid, &ab);
        CHECK(ab.eState == SH_AK_NO_MORE_DATA);
        CHECK(ab.uValidFrames >= 54 && ab.uValidFrames <= 56);
        CHECK(APPROX(buf_data[10], (10.0f * 1.8375f) / 100.0f, 1e-3));
        sh_audio_mixer_reclaim();
    }

    /* 3c. Looping + fade-out stop */
    fake_be_reset();
    sh_audio_mixer_reset();
    {
        float wave[4] = { 0.2f, 0.4f, 0.6f, 0.8f };
        sh_audio_play_opts o;
        uint32_t v, pid;
        memset(&o, 0, sizeof o); o.volume = 1.0f; o.pitch = 1.0f; o.loop = 1;
        v = sh_audio_mixer_play_pcm(wave, 4, 48000, 1, &o);
        pid = sh_audio_mixer_bus_2d_playing_id();

        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 16;
        sh_audio_mixer_ak_execute(pid, &ab);
        CHECK(ab.eState == SH_AK_DATA_READY && ab.uValidFrames == 16);
        /* Check wrap at indices 0, 4, 8, 12 */
        CHECK(APPROX(buf_data[0], 0.2f, 1e-5) && APPROX(buf_data[4], 0.2f, 1e-5) && APPROX(buf_data[7], 0.8f, 1e-5));
        CHECK(sh_audio_mixer_is_playing(v) == 1);

        /* Fade out over 2 ms (= 96 frames at 48 kHz) */
        CHECK(sh_audio_mixer_stop_voice(v, 2) == 1);
        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 128;
        sh_audio_mixer_ak_execute(pid, &ab);
        CHECK(ab.eState == SH_AK_NO_MORE_DATA && ab.uValidFrames == 96);
        CHECK(buf_data[0] > buf_data[92]); /* faded down */
        CHECK(sh_audio_mixer_is_playing(v) == 0);
        sh_audio_mixer_reclaim();
    }

    /* 3d. playingID multiplexing across simultaneous 2D stereo bus & two 3D mono voices + map_end reset */
    sh_audio_mixer_reset();
    fake_be_reset();
    {
        float s2d[256], s3a[256], s3b[256];
        sh_audio_play_opts o2d, o3a, o3b;
        uint32_t v2d, v3a, v3b, p2d, p3a, p3b;
        int i;

        for (i = 0; i < 256; i++) { s2d[i] = 0.25f; s3a[i] = 0.50f; s3b[i] = -0.75f; }
        memset(&o2d, 0, sizeof o2d); o2d.volume = 1.0f; o2d.pitch = 1.0f; o2d.loop = 1;
        memset(&o3a, 0, sizeof o3a); o3a.volume = 1.0f; o3a.pitch = 1.0f; o3a.is_3d = 1; o3a.has_pos = 1;
        o3a.pos[0] = 10.0f; o3a.pos[1] = 20.0f; o3a.pos[2] = 30.0f;
        memset(&o3b, 0, sizeof o3b); o3b.volume = 1.0f; o3b.pitch = 1.0f; o3b.is_3d = 1; o3b.loop = 1; o3b.has_pos = 1;
        o3b.pos[0] = -5.0f; o3b.pos[1] = 15.0f; o3b.pos[2] = 40.0f;

        v2d = sh_audio_mixer_play_pcm(s2d, 256, 48000, 1, &o2d);
        v3a = sh_audio_mixer_play_pcm(s3a, 256, 48000, 1, &o3a);
        /* Verify Y/Z swap on 3D position: idTech (10, 20, 30) -> Wwise (10, 30, 20) */
        CHECK(APPROX(g_fake_last_wwise_pos[0], 10.0f, 1e-5) &&
              APPROX(g_fake_last_wwise_pos[1], 30.0f, 1e-5) &&
              APPROX(g_fake_last_wwise_pos[2], 20.0f, 1e-5));
        v3b = sh_audio_mixer_play_pcm(s3b, 256, 48000, 1, &o3b);

        CHECK(g_fake_post_2d == 1 && g_fake_post_3d == 2);
        CHECK(g_fake_reg_objs == 3); /* dedicated 2D bus obj + 2 temp 3D objs */
        p2d = sh_audio_mixer_voice_playing_id(v2d);
        p3a = sh_audio_mixer_voice_playing_id(v3a);
        p3b = sh_audio_mixer_voice_playing_id(v3b);
        CHECK(p2d != p3a && p2d != p3b && p3a != p3b);

        /* Verify GetFormat multiplexing by playingID */
        sh_audio_mixer_ak_get_format(p2d, &af);
        CHECK(af.channelConfig == SH_AK_CHCFG_STEREO && af.uFormatWord == SH_AK_FMT_FLOAT32_STEREO);
        sh_audio_mixer_ak_get_format(p3a, &af);
        CHECK(af.channelConfig == SH_AK_CHCFG_MONO && af.uFormatWord == SH_AK_FMT_FLOAT32_MONO);
        sh_audio_mixer_ak_get_format(p3b, &af);
        CHECK(af.channelConfig == SH_AK_CHCFG_MONO && af.uFormatWord == SH_AK_FMT_FLOAT32_MONO);

        /* Execute each playingID independently -> clean isolation! */
        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_STEREO; ab.uMaxFrames = 64;
        sh_audio_mixer_ak_execute(p2d, &ab);
        CHECK(ab.eState == SH_AK_DATA_READY && APPROX(buf_data[0], 0.25f, 1e-5) && APPROX(buf_data[64], 0.25f, 1e-5));

        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_MONO; ab.uMaxFrames = 256;
        sh_audio_mixer_ak_execute(p3a, &ab);
        CHECK(ab.eState == SH_AK_NO_MORE_DATA && ab.uValidFrames == 256 && APPROX(buf_data[0], 0.50f, 1e-5));
        CHECK(sh_audio_mixer_is_playing(v3a) == 0);
        sh_audio_mixer_reclaim();
        CHECK(g_fake_unreg_objs == 1); /* v3a's temp 3D obj unregistered on reclaim! */

        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_MONO; ab.uMaxFrames = 64;
        sh_audio_mixer_ak_execute(p3b, &ab);
        CHECK(ab.eState == SH_AK_DATA_READY && APPROX(buf_data[0], -0.75f, 1e-5));

        /* map_end reset: zeroes remaining voices, stops Wwise playing IDs, unregisters remaining temp 3D obj + 2D bus obj */
        sh_audio_mixer_reset();
        CHECK(sh_audio_mixer_active_count() == 0);
        CHECK(g_fake_unreg_objs == 3);
        CHECK(g_fake_stops >= 2);

        /* Stray Execute call after reset cleanly returns AK_NoMoreData with 0 frames */
        memset(&ab, 0, sizeof ab);
        ab.pData = buf_data; ab.channelConfig = SH_AK_CHCFG_MONO; ab.uMaxFrames = 64;
        sh_audio_mixer_ak_execute(p3b, &ab);
        CHECK(ab.eState == SH_AK_NO_MORE_DATA && ab.uValidFrames == 0);
    }
    printf("  [mixer_core] ok\n");
}

/* ============================================================ 4. End-to-End Lua audio.play_wav Tests */

static int g_lua_bank_loads = 0;
static uint32_t g_lua_bank_id = 0;
static uint8_t *g_fixture_wav = NULL;
static size_t   g_fixture_wav_len = 0;

static int lua_load_bank_mem(const void *data, uint32_t size, uint32_t bank_id)
{
    (void)data; (void)size;
    g_lua_bank_loads++;
    g_lua_bank_id = bank_id;
    return 1;
}

static int lua_read_asset(const char *salt, const char *rel_path, uint8_t **out_bytes, size_t *out_len)
{
    uint8_t *copy;
    if (!salt || strcmp(salt, "audiomod") != 0) return 0;
    if (!rel_path || strcmp(rel_path, "sound/beep.wav") != 0) return 0;
    copy = (uint8_t *)malloc(g_fixture_wav_len);
    if (!copy) return 0;
    memcpy(copy, g_fixture_wav, g_fixture_wav_len);
    *out_bytes = copy;
    *out_len = g_fixture_wav_len;
    return 1;
}

static void lua_free_asset(uint8_t *bytes) { free(bytes); }
static int  lua_pcm_avail(void) { return 1; }
static uint32_t lua_id_str(const char *s) { return sh_audio_fnv1_32(s); }

static const char *k_lua_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    assert(audio.pcm_available() == true)\n"
    "    local ok_bad, bad = audio.play_wav('sound/missing.wav')\n"
    "    assert(not ok_bad and bad == 0)\n"
    "    local ok_v1, v1 = audio.play_wav('sound/beep.wav', { volume = 0.8, pitch = 1.25, loop = true })\n"
    "    assert(ok_v1 and v1 > 0)\n"
    "    assert(audio.is_voice_playing(v1) == true)\n"
    "    assert(audio.set_voice_volume(v1, 0.5) == true)\n"
    "    local ok_v2, v2 = audio.play_wav('sound/beep.wav', { position = { x = 100, y = 200, z = 300 }, loop = true })\n"
    "    assert(ok_v2 and v2 > 0 and v2 ~= v1)\n"
    "    assert(audio.is_voice_playing(v2) == true)\n"
    "    assert(audio.stop_voice(v1) == true)\n"
    "    assert(audio.is_voice_playing(v1) == false)\n"
    "    assert(audio.is_voice_playing(v2) == true)\n"
    "    local ok_v3, v3 = audio.play_wav('sound/beep.wav', { loop = true })\n"
    "    assert(ok_v3 and v3 > 0 and audio.stop_all_voices() == true)\n"
    "    assert(audio.is_voice_playing(v2) == false and audio.is_voice_playing(v3) == false)\n"
    "    local ok_v4, v4 = audio.play_wav('sound/beep.wav', { position = { x = 100, y = 200, z = 300 }, loop = true })\n"
    "    assert(ok_v4 and v4 > 0 and audio.is_voice_playing(v4) == true)\n"
    "end)\n";

static int s_list(void *ctx, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)ctx; (void)salt;
    fn(fc, "main.lua");
    return 1;
}

static int s_read(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx; (void)salt; (void)rel;
    *text = _strdup(k_lua_script);
    *len = strlen(k_lua_script);
    return 1;
}

static void s_rel(void *ctx, char *text) { (void)ctx; free(text); }

static void test_lua_audio_e2e(void)
{
    int16_t samples[64];
    sh_script_audio_engine aeng;
    sh_script_source src = { NULL, s_list, s_read, s_rel };
    sh_script_mod_desc mod = { "audiomod", "Audio Mod" };
    int i;

    for (i = 0; i < 64; i++) samples[i] = (int16_t)(i * 256);
    g_fixture_wav = make_wav(1, 1, 48000, 16, samples, sizeof samples, 0, &g_fixture_wav_len);

    fake_be_reset();
    g_lua_bank_loads = 0;
    g_lua_bank_id = 0;

    memset(&aeng, 0, sizeof aeng);
    aeng.id_from_string = lua_id_str;
    aeng.post_event = f_post_event;
    aeng.stop_playing = f_stop_playing;
    aeng.register_obj = f_reg_obj;
    aeng.unregister_obj = f_unreg_obj;
    aeng.set_position = f_set_pos;
    aeng.pcm_available = lua_pcm_avail;
    aeng.load_bank_mem = lua_load_bank_mem;
    aeng.read_asset = lua_read_asset;
    aeng.free_asset = lua_free_asset;

    sh_script_audio_set_engine(&aeng);
    sh_script_audio_register();

    CHECK(sh_script_map_start(&mod, 1, &src, 42, 0.0) == 1);
    if (sh_script_status("audiomod") != SH_SCRIPT_RUNNING) {
        char *stop_line = sh_script_stop_line_dup("audiomod");
        printf("  stop_line: %s\n", stop_line ? stop_line : "(none)");
        free(stop_line);
    }
    CHECK(sh_script_status("audiomod") == SH_SCRIPT_RUNNING);
    /* Lazy sysbank load occurred exactly once with SH_AUDIO_SYSBANK_ID */
    CHECK(g_lua_bank_loads == 1 && g_lua_bank_id == SH_AUDIO_SYSBANK_ID);
    /* v4 (3D looping voice) is still active until map_end; 2D bus + v2 were unregistered by stop_all_voices */
    CHECK(sh_audio_mixer_active_count() == 1);
    CHECK(g_fake_reg_objs == 3 && g_fake_unreg_objs == 2);
    /* Check Wwise Y/Z swap on Lua position {100, 200, 300} -> (100, 300, 200) */
    CHECK(APPROX(g_fake_last_wwise_pos[0], 100.0f, 1e-5) &&
          APPROX(g_fake_last_wwise_pos[1], 300.0f, 1e-5) &&
          APPROX(g_fake_last_wwise_pos[2], 200.0f, 1e-5));

    /* map_end teardown MUST stop v4 and unregister its temporary 3D Wwise game object! */
    sh_script_map_end();
    CHECK(sh_audio_mixer_active_count() == 0);
    CHECK(g_fake_unreg_objs == 3);
    CHECK(g_fake_stops >= 2);

    free(g_fixture_wav);
    g_fixture_wav = NULL;
    printf("  [lua_audio_e2e] ok\n");
}

static float g_client_ent_pos[3] = { 10.0f, 20.0f, 30.0f };
static int   g_client_ent_dummy = 1;

static void *ce_resolve(uint32_t spawn_id)
{
    return spawn_id == 777u ? &g_client_ent_dummy : NULL;
}

static uint32_t ce_spawn_id(void *ent)
{
    return ent == &g_client_ent_dummy ? 777u : SH_SCRIPT_SPAWN_ID_NONE;
}

static int ce_origin(void *ent, float out[3])
{
    if (ent != &g_client_ent_dummy) return 0;
    out[0] = g_client_ent_pos[0];
    out[1] = g_client_ent_pos[1];
    out[2] = g_client_ent_pos[2];
    return 1;
}

static int l_client_ent(lua_State *L)
{
    sh_script_api_push_engine_entity(L, &g_client_ent_dummy);
    return 1;
}

static const char *k_client_audio_script =
    "api = 1\n"
    "on.map_start(function()\n"
    "    local e = client_ent()\n"
    "    assert(e ~= nil)\n"
    "    local ok_v, v = audio.play_wav('sound/beep.wav', { entity = e, loop = true })\n"
    "    assert(ok_v and v > 0 and audio.is_voice_playing(v) == true)\n"
    "end)\n";

static int s_read_client(void *ctx, const char *salt, const char *rel, char **text, size_t *len)
{
    (void)ctx; (void)salt; (void)rel;
    *text = _strdup(k_client_audio_script);
    *len = strlen(k_client_audio_script);
    return 1;
}

static void test_client_realm_3d_audio_tick(void)
{
    int16_t samples[64];
    sh_script_engine seng;
    sh_script_audio_engine aeng;
    sh_script_source src = { NULL, s_list, s_read_client, s_rel };
    sh_script_mod_desc mod = { "audiomod", "Audio Mod" };
    int i;

    for (i = 0; i < 64; i++) samples[i] = (int16_t)(i * 256);
    g_fixture_wav = make_wav(1, 1, 48000, 16, samples, sizeof samples, 0, &g_fixture_wav_len);

    fake_be_reset();
    g_client_ent_pos[0] = 10.0f; g_client_ent_pos[1] = 20.0f; g_client_ent_pos[2] = 30.0f;

    memset(&seng, 0, sizeof seng);
    seng.resolve = ce_resolve;
    seng.spawn_id = ce_spawn_id;
    seng.origin = ce_origin;
    sh_script_api_set_engine(&seng);
    sh_script_handles_set_resolver(ce_resolve);
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "client_ent", l_client_ent);

    memset(&aeng, 0, sizeof aeng);
    aeng.id_from_string = lua_id_str;
    aeng.post_event = f_post_event;
    aeng.stop_playing = f_stop_playing;
    aeng.register_obj = f_reg_obj;
    aeng.unregister_obj = f_unreg_obj;
    aeng.set_position = f_set_pos;
    aeng.pcm_available = lua_pcm_avail;
    aeng.load_bank_mem = lua_load_bank_mem;
    aeng.read_asset = lua_read_asset;
    aeng.free_asset = lua_free_asset;
    sh_script_audio_set_engine(&aeng);
    sh_script_audio_register();

    sh_script_set_realm(SH_API_REALM_CLIENT);
    CHECK(sh_script_map_start(&mod, 1, &src, 7, 0.0) == 1);
    CHECK(sh_script_status("audiomod") == SH_SCRIPT_RUNNING);
    CHECK(sh_audio_mixer_active_count() == 1);
    /* Initial 3D voice position matches entity origin (10, 20, 30) -> Wwise (10, 30, 20) */
    CHECK(APPROX(g_fake_last_wwise_pos[0], 10.0f, 1e-5) &&
          APPROX(g_fake_last_wwise_pos[1], 30.0f, 1e-5) &&
          APPROX(g_fake_last_wwise_pos[2], 20.0f, 1e-5));

    /* Move entity and advance a client frame tick: sh_script_audio_tick must run via sh_script_tick */
    g_client_ent_pos[0] = 400.0f; g_client_ent_pos[1] = 500.0f; g_client_ent_pos[2] = 600.0f;
    sh_script_tick(0.05, 0.05);
    CHECK(APPROX(g_fake_last_wwise_pos[0], 400.0f, 1e-5) &&
          APPROX(g_fake_last_wwise_pos[1], 600.0f, 1e-5) &&
          APPROX(g_fake_last_wwise_pos[2], 500.0f, 1e-5));

    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    sh_script_handles_set_resolver(NULL);
    sh_script_api_set_engine(NULL);
    CHECK(sh_audio_mixer_active_count() == 0);
    free(g_fixture_wav);
    g_fixture_wav = NULL;
    printf("  [client_realm_3d_audio_tick] ok\n");
}

int main(void)
{
    test_wav_decoder();
    test_sysbank_v113();
    test_mixer_core();
    test_lua_audio_e2e();
    test_client_realm_3d_audio_tick();
    if (g_fail) return 1;
    printf("audio_mixer_test: ok\n");
    return 0;
}
