/* audio_decode.c -- RIFF/WAVE PCM & IEEE-float decoder with pluggable format dispatch. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "audio_decode.h"

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static float sanitize_float(float v)
{
    /* Reject NaN and +/-Inf from malformed float WAV payloads. */
    if (!(v == v) || v > 1.0e6f || v < -1.0e6f) return 0.0f;
    return v;
}

void sh_audio_pcm_free(sh_audio_pcm *pcm)
{
    if (!pcm) return;
    free(pcm->samples);
    memset(pcm, 0, sizeof *pcm);
}

const char *sh_audio_decode_reason(int code)
{
    switch (code) {
    case SH_AUDIO_DECODE_OK:              return "ok";
    case SH_AUDIO_DECODE_ERR_UNSUPPORTED: return "unsupported audio encoding";
    case SH_AUDIO_DECODE_ERR_OGG_UNIMPL:  return "ogg/vorbis decoding is not built in yet (convert to .wav)";
    case SH_AUDIO_DECODE_ERR_OOM:         return "out of memory";
    default:                              return "invalid or truncated audio file";
    }
}

int sh_audio_decode_wav(const uint8_t *bytes, size_t len, sh_audio_pcm *out)
{
    /* Standard KSDATAFORMAT_SUBTYPE tail bytes 2..15 for PCM (0x0001) and IEEE_FLOAT (0x0003). */
    static const uint8_t k_ks_guid_tail[14] = {
        0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
        0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
    };
    size_t riff_end, off;
    uint32_t riff_size;
    int have_fmt = 0, have_data = 0;
    uint16_t fmt_tag = 0, channels = 0, block_align = 0, bits = 0;
    uint32_t sample_rate = 0;
    const uint8_t *data_ptr = NULL;
    size_t data_len = 0;
    size_t bytes_per_sample, min_block_align;
    uint32_t frame_count;
    size_t total_samples;
    float *pcm;
    uint32_t f;
    uint16_t c;

    if (!out) return SH_AUDIO_DECODE_ERR_INVALID;
    memset(out, 0, sizeof *out);
    if (!bytes || len < 12) return SH_AUDIO_DECODE_ERR_INVALID;
    if (memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WAVE", 4) != 0)
        return SH_AUDIO_DECODE_ERR_INVALID;

    riff_size = rd_u32(bytes + 4);
    /* Tolerate slightly over-stated RIFF size if truncated to file length,
     * but never read past len, and clamp riff_end to min(len, 8 + riff_size). */
    if (riff_size >= 4 && (size_t)riff_size <= len - 8)
        riff_end = 8u + (size_t)riff_size;
    else
        riff_end = len;

    off = 12;
    while (off + 8 <= riff_end) {
        const uint8_t *hdr = bytes + off;
        uint32_t csz = rd_u32(hdr + 4);
        size_t payload_off = off + 8;
        size_t next_off;

        if ((size_t)csz > riff_end - payload_off)
            return SH_AUDIO_DECODE_ERR_INVALID;

        if (memcmp(hdr, "fmt ", 4) == 0 && !have_fmt) {
            const uint8_t *fp = bytes + payload_off;
            if (csz < 16) return SH_AUDIO_DECODE_ERR_INVALID;
            fmt_tag = rd_u16(fp + 0);
            channels = rd_u16(fp + 2);
            sample_rate = rd_u32(fp + 4);
            block_align = rd_u16(fp + 12);
            bits = rd_u16(fp + 14);
            if (fmt_tag == 0xFFFEu) {
                uint16_t cb_size;
                uint16_t sub_tag;
                if (csz < 40) return SH_AUDIO_DECODE_ERR_INVALID;
                cb_size = rd_u16(fp + 16);
                if (cb_size < 22) return SH_AUDIO_DECODE_ERR_INVALID;
                if (memcmp(fp + 26, k_ks_guid_tail, sizeof k_ks_guid_tail) != 0)
                    return SH_AUDIO_DECODE_ERR_UNSUPPORTED;
                sub_tag = rd_u16(fp + 24);
                fmt_tag = sub_tag;
            }
            have_fmt = 1;
        } else if (memcmp(hdr, "data", 4) == 0 && !have_data) {
            data_ptr = bytes + payload_off;
            data_len = (size_t)csz;
            have_data = 1;
        }

        /* RIFF chunks are word-aligned (pad byte when size is odd). */
        next_off = payload_off + (size_t)csz;
        if ((csz & 1u) != 0 && next_off < riff_end)
            next_off++;
        off = next_off;
    }

    if (!have_fmt || !have_data) return SH_AUDIO_DECODE_ERR_INVALID;
    if (channels < 1 || channels > 2) return SH_AUDIO_DECODE_ERR_UNSUPPORTED;
    if (sample_rate < SH_AUDIO_DECODE_MIN_RATE || sample_rate > SH_AUDIO_DECODE_MAX_RATE)
        return SH_AUDIO_DECODE_ERR_UNSUPPORTED;

    if (fmt_tag == 1u) {
        if (bits != 8 && bits != 16 && bits != 24 && bits != 32)
            return SH_AUDIO_DECODE_ERR_UNSUPPORTED;
    } else if (fmt_tag == 3u) {
        if (bits != 32)
            return SH_AUDIO_DECODE_ERR_UNSUPPORTED;
    } else {
        return SH_AUDIO_DECODE_ERR_UNSUPPORTED;
    }

    bytes_per_sample = (size_t)bits / 8u;
    min_block_align = (size_t)channels * bytes_per_sample;
    if (block_align < min_block_align)
        return SH_AUDIO_DECODE_ERR_INVALID;

    if (data_len < (size_t)block_align)
        return SH_AUDIO_DECODE_ERR_INVALID;
    if (data_len / (size_t)block_align > (size_t)SH_AUDIO_DECODE_MAX_FRAMES)
        return SH_AUDIO_DECODE_ERR_UNSUPPORTED;

    frame_count = (uint32_t)(data_len / (size_t)block_align);
    if (frame_count == 0) return SH_AUDIO_DECODE_ERR_INVALID;

    total_samples = (size_t)frame_count * (size_t)channels;
    pcm = (float *)malloc(total_samples * sizeof(float));
    if (!pcm) return SH_AUDIO_DECODE_ERR_OOM;

    for (f = 0; f < frame_count; f++) {
        const uint8_t *frame = data_ptr + (size_t)f * (size_t)block_align;
        float *dst = pcm + (size_t)f * (size_t)channels;
        for (c = 0; c < channels; c++) {
            const uint8_t *sp = frame + (size_t)c * bytes_per_sample;
            float s = 0.0f;
            if (fmt_tag == 3u) {
                float fv = 0.0f;
                memcpy(&fv, sp, 4);
                s = sanitize_float(fv);
            } else if (bits == 8) {
                s = ((float)sp[0] - 128.0f) * (1.0f / 128.0f);
            } else if (bits == 16) {
                int16_t iv = (int16_t)rd_u16(sp);
                s = (float)iv * (1.0f / 32768.0f);
            } else if (bits == 24) {
                int32_t iv = (int32_t)sp[0] |
                             ((int32_t)sp[1] << 8) |
                             ((int32_t)sp[2] << 16);
                if (iv & 0x800000) iv |= ~0xFFFFFF;
                s = (float)iv * (1.0f / 8388608.0f);
            } else { /* 32-bit signed PCM */
                int32_t iv = (int32_t)rd_u32(sp);
                s = (float)((double)iv * (1.0 / 2147483648.0));
            }
            dst[c] = s;
        }
    }

    out->samples = pcm;
    out->frame_count = frame_count;
    out->sample_rate = sample_rate;
    out->channels = channels;
    return SH_AUDIO_DECODE_OK;
}

static int decode_ogg_stub(const uint8_t *bytes, size_t len, sh_audio_pcm *out)
{
    (void)bytes;
    (void)len;
    if (out) memset(out, 0, sizeof *out);
    return SH_AUDIO_DECODE_ERR_OGG_UNIMPL;
}

typedef struct audio_decoder_entry {
    const char         *magic;
    size_t              magic_len;
    sh_audio_decoder_fn fn;
} audio_decoder_entry;

static const audio_decoder_entry k_decoders[] = {
    { "RIFF", 4, sh_audio_decode_wav },
    { "OggS", 4, decode_ogg_stub     },
};

int sh_audio_decode(const uint8_t *bytes, size_t len, sh_audio_pcm *out)
{
    size_t i;
    if (!out) return SH_AUDIO_DECODE_ERR_INVALID;
    memset(out, 0, sizeof *out);
    if (!bytes || len < 4) return SH_AUDIO_DECODE_ERR_INVALID;
    for (i = 0; i < sizeof(k_decoders) / sizeof(k_decoders[0]); i++) {
        if (len >= k_decoders[i].magic_len &&
            memcmp(bytes, k_decoders[i].magic, k_decoders[i].magic_len) == 0) {
            return k_decoders[i].fn(bytes, len, out);
        }
    }
    return SH_AUDIO_DECODE_ERR_INVALID;
}
