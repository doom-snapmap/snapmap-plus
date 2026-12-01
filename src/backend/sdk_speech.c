/* sdk_speech.c -- Phase 5 Lane A3: `type speech` SDK parser + Refresh-time SAPI 5 PCM baker. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#ifndef SH_SPEECH_PURE
#include <sapi.h>
#endif

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk_speech.h"
#include "sdkparse.h"
#include "modlook.h"
#include "sha256.h"

static void copyz(char *dst, size_t cap, const char *src)
{
    if (!dst || !cap) return;
    if (!src) { dst[0] = 0; return; }
    snprintf(dst, cap, "%s", src);
}

int sh_sdk_speech_is_decl(const char *text, size_t len)
{
    char kind[32];
    if (!text || !len) return 0;
    return sdk_first_type(text, len, kind, sizeof kind) && !strcmp(kind, "speech");
}

int sh_sdk_speech_parse(const char *path, const char *text, size_t len,
                        sh_speech_spec *out, char *why, size_t why_len)
{
    static const char *const k_fields[] = { "text", "voice", "rate", "pitch", "volume", "sample_rate" };
    char kind[32];
    sdk_doc d;
    int r, has_text = 0;
    size_t i;

    if (why && why_len) why[0] = 0;
    if (!text || !out) return SH_LOOK_SAME;
    if (!sdk_first_type(text, len, kind, sizeof kind) || strcmp(kind, "speech"))
        return SH_LOOK_SAME;

    memset(out, 0, sizeof *out);
    out->rate = 0;
    out->pitch = 0;
    out->volume = 100;
    out->sample_rate = 24000;

    r = sdk_parse(path, text, len, &d, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);
        if (sdk_is(&it->atoms[0], "text")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'text' needs a quoted string.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            sdk_text(&it->atoms[1], out->text, sizeof out->text);
            has_text = 1;
        } else if (sdk_is(&it->atoms[0], "voice")) {
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_STRING && it->atoms[1].kind != SDK_A_WORD)) {
                sdk_say(why, why_len, &d, it->line, "'voice' needs a voice name string.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            sdk_text(&it->atoms[1], out->voice, sizeof out->voice);
        } else if (sdk_is(&it->atoms[0], "rate")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'rate' needs a number from -10 to 10.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            v = it->atoms[1].num;
            if (v < -10.0 || v > 10.0) {
                sdk_say(why, why_len, &d, it->line, "'rate' must be between -10 and 10.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            out->rate = (int)llround(v);
        } else if (sdk_is(&it->atoms[0], "pitch")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'pitch' needs a number from -10 to 10.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            v = it->atoms[1].num;
            if (v < -10.0 || v > 10.0) {
                sdk_say(why, why_len, &d, it->line, "'pitch' must be between -10 and 10.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            out->pitch = (int)llround(v);
        } else if (sdk_is(&it->atoms[0], "volume")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'volume' needs a number from 0 to 100.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            v = it->atoms[1].num;
            if (v < 0.0 || v > 100.0) {
                sdk_say(why, why_len, &d, it->line, "'volume' must be between 0 and 100.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            out->volume = (int)llround(v);
        } else if (sdk_is(&it->atoms[0], "sample_rate")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'sample_rate' needs a number from 8000 to 48000.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            v = it->atoms[1].num;
            if (v < 8000.0 || v > 48000.0) {
                sdk_say(why, why_len, &d, it->line, "'sample_rate' must be between 8000 and 48000.");
                sdk_doc_free(&d);
                return SH_LOOK_MISTAKE;
            }
            out->sample_rate = (int)llround(v);
        } else {
            const char *nearest = it->atoms[0].kind == SDK_A_WORD
                ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, k_fields, sizeof k_fields / sizeof k_fields[0])
                : NULL;
            if (nearest)
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a speech; the nearest is '%s'.", w, nearest);
            else
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a speech.", w);
            sdk_doc_free(&d);
            return SH_LOOK_MISTAKE;
        }
    }

    if (!has_text || !out->text[0]) {
        sdk_say(why, why_len, &d, d.root->count ? d.root->items[0].line : 1,
                "a speech decl must set a non-empty 'text' string.");
        sdk_doc_free(&d);
        return SH_LOOK_MISTAKE;
    }

    sdk_doc_free(&d);
    return SH_LOOK_CHANGED;
}

void sh_sdk_speech_cache_key(const sh_speech_spec *spec, char hex65[65])
{
    sh_sha256 h;
    char hdr[256];
    sh_sha256_init(&h);
    snprintf(hdr, sizeof hdr, "sh_speech_v1\nvoice=%s\nrate=%d\npitch=%d\nvolume=%d\nsr=%d\ntext=",
             spec ? spec->voice : "",
             spec ? spec->rate : 0,
             spec ? spec->pitch : 0,
             spec ? spec->volume : 100,
             spec ? spec->sample_rate : 24000);
    sh_sha256_update(&h, hdr, strlen(hdr));
    if (spec && spec->text[0])
        sh_sha256_update(&h, spec->text, strlen(spec->text));
    sh_sha256_hex(&h, hex65, 65);
}

/* ---------------- File helpers ---------------- */

static int read_whole_file(const char *path, uint8_t **out, size_t *out_len)
{
    FILE *fp = NULL;
    long sz;
    uint8_t *buf;
    if (!path || !out || !out_len) return 0;
    *out = NULL;
    *out_len = 0;
    if (fopen_s(&fp, path, "rb") != 0 || !fp) return 0;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 0; }
    sz = ftell(fp);
    if (sz <= 44 || sz > 32 * 1024 * 1024) { fclose(fp); return 0; }
    rewind(fp);
    buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return 0; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    *out = buf;
    *out_len = (size_t)sz;
    return 1;
}

static int write_whole_file_atomic(const char *path, const uint8_t *data, size_t len)
{
    char tmp[MAX_PATH + 32];
    FILE *fp = NULL;
    if (!path || !data || !len) return 0;
    snprintf(tmp, sizeof tmp, "%s.tmp.%lu", path, (unsigned long)GetCurrentThreadId());
    if (fopen_s(&fp, tmp, "wb") != 0 || !fp) return 0;
    if (fwrite(data, 1, len, fp) != len) {
        fclose(fp);
        DeleteFileA(tmp);
        return 0;
    }
    fclose(fp);
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp);
        return 0;
    }
    return 1;
}

/* ---------------- Deterministic pure fallback WAV synth (tests / headless fallback) ---------------- */

static int synth_fallback_wav(const sh_speech_spec *spec, uint8_t **out_wav, size_t *out_len)
{
    uint32_t sr = (spec && spec->sample_rate >= 8000 && spec->sample_rate <= 48000)
        ? (uint32_t)spec->sample_rate : 24000u;
    size_t text_len = spec ? strlen(spec->text) : 4;
    double dur = 0.12 + 0.015 * (double)(text_len > 60 ? 60 : text_len);
    uint32_t nframes = (uint32_t)(sr * dur);
    uint32_t data_bytes = nframes * 2u;
    uint32_t riff_size = 36u + data_bytes;
    uint8_t *wav;
    int16_t *pcm;
    uint32_t i;
    double base_freq = 220.0 * pow(2.0, (spec ? spec->pitch : 0) / 12.0);
    double gain = ((spec ? spec->volume : 100) / 100.0) * 6000.0;

    wav = (uint8_t *)malloc(44u + data_bytes);
    if (!wav) return 0;
    memcpy(wav + 0,  "RIFF", 4);
    memcpy(wav + 4,  &riff_size, 4);
    memcpy(wav + 8,  "WAVE", 4);
    memcpy(wav + 12, "fmt ", 4);
    {
        uint32_t fmt_sz = 16u;
        uint16_t audio_fmt = 1u, ch = 1u, blk = 2u, bps = 16u;
        uint32_t byte_rate = sr * 2u;
        memcpy(wav + 16, &fmt_sz, 4);
        memcpy(wav + 20, &audio_fmt, 2);
        memcpy(wav + 22, &ch, 2);
        memcpy(wav + 24, &sr, 4);
        memcpy(wav + 28, &byte_rate, 4);
        memcpy(wav + 32, &blk, 2);
        memcpy(wav + 34, &bps, 2);
    }
    memcpy(wav + 36, "data", 4);
    memcpy(wav + 40, &data_bytes, 4);

    pcm = (int16_t *)(wav + 44);
    for (i = 0; i < nframes; i++) {
        double t = (double)i / (double)sr;
        double env = 1.0;
        if (i < sr / 40u) env = (double)i / (double)(sr / 40u);
        else if (i + sr / 40u > nframes) env = (double)(nframes - i) / (double)(sr / 40u);
        double s = sin(2.0 * 3.14159265358979323846 * base_freq * t) * gain * env;
        pcm[i] = (int16_t)s;
    }
    *out_wav = wav;
    *out_len = 44u + data_bytes;
    return 1;
}

/* ---------------- Inline voice-modulation tag -> SAPI 5 XML ---------------- */

static int sp_parse_tag_int(const char *s, size_t n, int lo, int hi, int *out)
{
    char buf[32];
    char *end = NULL;
    long v;
    while (n && (*s == ' ' || *s == '\t' || *s == '=')) { s++; n--; }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    if (!n || n >= sizeof buf) return 0;
    memcpy(buf, s, n);
    buf[n] = 0;
    v = strtol(buf, &end, 10);
    if (!end || *end != 0) return 0;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    *out = (int)v;
    return 1;
}

static size_t sp_append(char *out, size_t cap, size_t o, const char *s, size_t n)
{
    if (!out || !cap || o + 1 >= cap) return o;
    if (n > cap - 1 - o) n = cap - 1 - o;
    memcpy(out + o, s, n);
    return o + n;
}

static size_t sp_append_str(char *out, size_t cap, size_t o, const char *s)
{
    return sp_append(out, cap, o, s, strlen(s));
}

size_t sh_sdk_speech_format_xml(const char *utf8, int base_pitch, char *out, size_t cap)
{
    enum { TAG_PITCH = 1, TAG_RATE = 2, TAG_VOL = 3, TAG_EMPH = 4 };
    int stack[16];
    int sp = 0;
    size_t len, o = 0, i;
    char tmp[64];

    if (!out || !cap) return 0;
    out[0] = 0;
    if (!utf8) return 0;
    len = strlen(utf8);

    if (base_pitch != 0) {
        if (base_pitch < -10) base_pitch = -10;
        if (base_pitch > 10) base_pitch = 10;
        snprintf(tmp, sizeof tmp, "<pitch absmiddle=\"%d\">", base_pitch);
        o = sp_append_str(out, cap, o, tmp);
    }

    for (i = 0; i < len && o + 1 < cap; ) {
        if (utf8[i] == '[') {
            size_t j = i + 1;
            while (j < len && utf8[j] != ']' && utf8[j] != '[' && j - i < 48) j++;
            if (j < len && utf8[j] == ']') {
                const char *tag = utf8 + i + 1;
                size_t tlen = j - (i + 1);
                int handled = 0, val = 0;

                if (tlen > 1 && tag[0] == '/') {
                    int want = 0;
                    if ((tlen == 6 && !_strnicmp(tag + 1, "pitch", 5)) ||
                        (tlen == 5 && !_strnicmp(tag + 1, "tone", 4))) want = TAG_PITCH;
                    else if ((tlen == 5 && !_strnicmp(tag + 1, "rate", 4)) ||
                             (tlen == 6 && !_strnicmp(tag + 1, "speed", 5))) want = TAG_RATE;
                    else if (tlen == 7 && !_strnicmp(tag + 1, "volume", 6)) want = TAG_VOL;
                    else if (tlen == 5 && !_strnicmp(tag + 1, "emph", 4)) want = TAG_EMPH;
                    if (want) {
                        int k, found = -1;
                        for (k = sp - 1; k >= 0; k--) if (stack[k] == want) { found = k; break; }
                        if (found >= 0) {
                            while (sp > found) {
                                int t = stack[--sp];
                                o = sp_append_str(out, cap, o,
                                    t == TAG_PITCH ? "</pitch>" :
                                    t == TAG_RATE  ? "</rate>"  :
                                    t == TAG_VOL   ? "</volume>" : "</emph>");
                            }
                        }
                        handled = 1;
                    }
                } else if (tlen == 4 && !_strnicmp(tag, "emph", 4)) {
                    if (sp < 16) {
                        stack[sp++] = TAG_EMPH;
                        o = sp_append_str(out, cap, o, "<emph>");
                    }
                    handled = 1;
                } else if (tlen > 6 && !_strnicmp(tag, "pause", 5) && (tag[5] == ' ' || tag[5] == '=')) {
                    if (sp_parse_tag_int(tag + 6, tlen - 6, 0, 5000, &val)) {
                        snprintf(tmp, sizeof tmp, "<silence msec=\"%d\"/>", val);
                        o = sp_append_str(out, cap, o, tmp);
                        handled = 1;
                    }
                } else if (tlen > 6 && !_strnicmp(tag, "pitch", 5) && (tag[5] == ' ' || tag[5] == '=')) {
                    if (sp < 16 && sp_parse_tag_int(tag + 6, tlen - 6, -10, 10, &val)) {
                        stack[sp++] = TAG_PITCH;
                        snprintf(tmp, sizeof tmp, "<pitch absmiddle=\"%d\">", val);
                        o = sp_append_str(out, cap, o, tmp);
                        handled = 1;
                    }
                } else if (tlen > 5 && !_strnicmp(tag, "tone", 4) && (tag[4] == ' ' || tag[4] == '=')) {
                    if (sp < 16 && sp_parse_tag_int(tag + 5, tlen - 5, -10, 10, &val)) {
                        stack[sp++] = TAG_PITCH;
                        snprintf(tmp, sizeof tmp, "<pitch absmiddle=\"%d\">", val);
                        o = sp_append_str(out, cap, o, tmp);
                        handled = 1;
                    }
                } else if (tlen > 5 && !_strnicmp(tag, "rate", 4) && (tag[4] == ' ' || tag[4] == '=')) {
                    if (sp < 16 && sp_parse_tag_int(tag + 5, tlen - 5, -10, 10, &val)) {
                        stack[sp++] = TAG_RATE;
                        snprintf(tmp, sizeof tmp, "<rate absspeed=\"%d\">", val);
                        o = sp_append_str(out, cap, o, tmp);
                        handled = 1;
                    }
                } else if (tlen > 6 && !_strnicmp(tag, "speed", 5) && (tag[5] == ' ' || tag[5] == '=')) {
                    if (sp < 16 && sp_parse_tag_int(tag + 6, tlen - 6, -10, 10, &val)) {
                        stack[sp++] = TAG_RATE;
                        snprintf(tmp, sizeof tmp, "<rate absspeed=\"%d\">", val);
                        o = sp_append_str(out, cap, o, tmp);
                        handled = 1;
                    }
                } else if (tlen > 7 && !_strnicmp(tag, "volume", 6) && (tag[6] == ' ' || tag[6] == '=')) {
                    if (sp < 16 && sp_parse_tag_int(tag + 7, tlen - 7, 0, 100, &val)) {
                        stack[sp++] = TAG_VOL;
                        snprintf(tmp, sizeof tmp, "<volume level=\"%d\">", val);
                        o = sp_append_str(out, cap, o, tmp);
                        handled = 1;
                    }
                }

                if (handled) {
                    i = j + 1;
                    continue;
                }
            }
        }

        if (utf8[i] == '&')      o = sp_append(out, cap, o, "&amp;", 5);
        else if (utf8[i] == '<') o = sp_append(out, cap, o, "&lt;", 4);
        else if (utf8[i] == '>') o = sp_append(out, cap, o, "&gt;", 4);
        else                     o = sp_append(out, cap, o, &utf8[i], 1);
        i++;
    }

    while (sp > 0) {
        int t = stack[--sp];
        o = sp_append_str(out, cap, o,
            t == TAG_PITCH ? "</pitch>" :
            t == TAG_RATE  ? "</rate>"  :
            t == TAG_VOL   ? "</volume>" : "</emph>");
    }
    if (base_pitch != 0)
        o = sp_append_str(out, cap, o, "</pitch>");
    out[o] = 0;
    return o;
}

/* ---------------- Windows SAPI 5 Refresh-time PCM baker ---------------- */

#ifndef SH_SPEECH_PURE

static const GUID k_CLSID_SpVoice =
    { 0x96749377, 0x3391, 0x11D2, { 0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96 } };
static const GUID k_IID_ISpVoice =
    { 0x6C44DF74, 0x72B9, 0x4992, { 0xA1, 0xEC, 0xEF, 0x99, 0x6E, 0x04, 0x22, 0xD4 } };
static const GUID k_CLSID_SpStream =
    { 0x715D9C59, 0x4442, 0x11D2, { 0x96, 0x05, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0x28 } };
static const GUID k_IID_ISpStream =
    { 0x12E3CCA9, 0x7518, 0x44C5, { 0xA5, 0xE7, 0xBA, 0x5A, 0x79, 0xCB, 0x92, 0x9E } };
static const GUID k_SPDFID_WaveFormatEx =
    { 0xC31ADBAE, 0x527F, 0x4FF5, { 0xA2, 0x30, 0xF6, 0x2B, 0xB6, 0x1F, 0xF7, 0x0C } };
static const GUID k_CLSID_SpObjectTokenCategory =
    { 0xA910187F, 0x0C7A, 0x45AC, { 0x92, 0xCC, 0x59, 0xED, 0xAF, 0xB7, 0x7B, 0x53 } };
static const GUID k_IID_ISpObjectTokenCategory =
    { 0x2D3D3845, 0x39AF, 0x4850, { 0xBB, 0xF9, 0x40, 0xB4, 0x97, 0x80, 0x01, 0x1D } };

static void select_sapi_voice_by_substring(ISpVoice *voice, const char *substr)
{
    ISpObjectTokenCategory *cat = NULL;
    IEnumSpObjectTokens *en = NULL;
    wchar_t want[128];
    ULONG i, count = 0;

    if (!voice || !substr || !substr[0]) return;
    if (MultiByteToWideChar(CP_UTF8, 0, substr, -1, want, 128) <= 0) return;
    _wcslwr_s(want, 128);

    if (FAILED(CoCreateInstance(&k_CLSID_SpObjectTokenCategory, NULL, CLSCTX_ALL,
                                &k_IID_ISpObjectTokenCategory, (void **)&cat)) || !cat)
        return;
    if (SUCCEEDED(ISpObjectTokenCategory_SetId(cat, SPCAT_VOICES, FALSE)) &&
        SUCCEEDED(ISpObjectTokenCategory_EnumTokens(cat, NULL, NULL, &en)) && en) {
        if (SUCCEEDED(IEnumSpObjectTokens_GetCount(en, &count))) {
            for (i = 0; i < count; i++) {
                ISpObjectToken *tok = NULL;
                LPWSTR desc = NULL;
                if (SUCCEEDED(IEnumSpObjectTokens_Next(en, 1, &tok, NULL)) && tok) {
                    if (SUCCEEDED(ISpObjectToken_GetStringValue(tok, NULL, &desc)) && desc) {
                        wchar_t low[256];
                        wcsncpy_s(low, 256, desc, _TRUNCATE);
                        _wcslwr_s(low, 256);
                        CoTaskMemFree(desc);
                        if (wcsstr(low, want) != NULL) {
                            ISpVoice_SetVoice(voice, tok);
                            ISpObjectToken_Release(tok);
                            break;
                        }
                    }
                    ISpObjectToken_Release(tok);
                }
            }
        }
        IEnumSpObjectTokens_Release(en);
    }
    ISpObjectTokenCategory_Release(cat);
}

static wchar_t *xml_escape_utf8_to_wide(const char *utf8, int pitch)
{
    size_t len = strlen(utf8);
    size_t cap = len * 8 + 512;
    char *xml = (char *)malloc(cap);
    int wlen;
    wchar_t *wbuf;
    if (!xml) return NULL;
    sh_sdk_speech_format_xml(utf8, pitch, xml, cap);

    wlen = MultiByteToWideChar(CP_UTF8, 0, xml, -1, NULL, 0);
    if (wlen <= 0) { free(xml); return NULL; }
    wbuf = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wbuf) { free(xml); return NULL; }
    MultiByteToWideChar(CP_UTF8, 0, xml, -1, wbuf, wlen);
    free(xml);
    return wbuf;
}

static int synth_sapi_wav(const sh_speech_spec *spec, uint8_t **out_wav, size_t *out_len,
                          char *why, size_t why_len)
{
    HRESULT hr_co, hr;
    int did_coinit = 0;
    ISpVoice *voice = NULL;
    ISpStream *stream = NULL;
    WAVEFORMATEX wfx;
    wchar_t tmp_dir[MAX_PATH], tmp_path[MAX_PATH];
    char tmp_path_a[MAX_PATH];
    wchar_t *wtext = NULL;
    int ok = 0;

    hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr_co)) did_coinit = 1;
    else if (hr_co != RPC_E_CHANGED_MODE) {
        copyz(why, why_len, "COM initialization failed for SAPI speech baking.");
        return 0;
    }

    if (GetTempPathW(MAX_PATH, tmp_dir) == 0 ||
        GetTempFileNameW(tmp_dir, L"shs", 0, tmp_path) == 0) {
        copyz(why, why_len, "could not create temporary file for SAPI speech baking.");
        goto done;
    }
    WideCharToMultiByte(CP_UTF8, 0, tmp_path, -1, tmp_path_a, MAX_PATH, NULL, NULL);

    hr = CoCreateInstance(&k_CLSID_SpVoice, NULL, CLSCTX_ALL, &k_IID_ISpVoice, (void **)&voice);
    if (FAILED(hr) || !voice) {
        copyz(why, why_len, "Windows SAPI 5 SpVoice is unavailable on this machine.");
        goto cleanup_file;
    }
    hr = CoCreateInstance(&k_CLSID_SpStream, NULL, CLSCTX_ALL, &k_IID_ISpStream, (void **)&stream);
    if (FAILED(hr) || !stream) {
        copyz(why, why_len, "Windows SAPI 5 SpStream is unavailable on this machine.");
        goto cleanup_file;
    }

    memset(&wfx, 0, sizeof wfx);
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 1;
    wfx.nSamplesPerSec = (DWORD)(spec->sample_rate >= 8000 ? spec->sample_rate : 24000);
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = 2;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    hr = ISpStream_BindToFile(stream, tmp_path, SPFM_CREATE_ALWAYS, &k_SPDFID_WaveFormatEx, &wfx, 0);
    if (FAILED(hr)) {
        copyz(why, why_len, "SAPI SpStream::BindToFile failed.");
        goto cleanup_file;
    }

    if (spec->voice[0]) select_sapi_voice_by_substring(voice, spec->voice);
    ISpVoice_SetOutput(voice, (IUnknown *)stream, TRUE);
    ISpVoice_SetRate(voice, (long)spec->rate);
    ISpVoice_SetVolume(voice, (USHORT)(spec->volume < 0 ? 0 : (spec->volume > 100 ? 100 : spec->volume)));

    wtext = xml_escape_utf8_to_wide(spec->text, spec->pitch);
    if (!wtext) {
        copyz(why, why_len, "out of memory preparing speech text.");
        goto cleanup_file;
    }

    hr = ISpVoice_Speak(voice, wtext, SPF_IS_XML, NULL);
    ISpStream_Close(stream);
    if (FAILED(hr)) {
        copyz(why, why_len, "SAPI SpVoice::Speak failed.");
        goto cleanup_file;
    }

    ok = read_whole_file(tmp_path_a, out_wav, out_len);
    if (!ok) copyz(why, why_len, "SAPI produced an empty or unreadable WAV file.");

cleanup_file:
    free(wtext);
    if (stream) ISpStream_Release(stream);
    if (voice)  ISpVoice_Release(voice);
    DeleteFileW(tmp_path);
done:
    if (did_coinit) CoUninitialize();
    return ok;
}

#endif /* !SH_SPEECH_PURE */

static sh_speech_synth_fn g_synth_override = NULL;

void sh_sdk_speech_set_synth(sh_speech_synth_fn fn)
{
    g_synth_override = fn;
}

int sh_sdk_speech_bake(const sh_speech_spec *spec, const char *cache_dir,
                       uint8_t **out_wav, size_t *out_len, int *cache_hit,
                       char *why, size_t why_len)
{
    char key[65];
    char cache_path[MAX_PATH + 80] = {0};

    if (why && why_len) why[0] = 0;
    if (cache_hit) *cache_hit = 0;
    if (!spec || !spec->text[0] || !out_wav || !out_len) {
        copyz(why, why_len, "invalid speech bake arguments.");
        return 0;
    }
    *out_wav = NULL;
    *out_len = 0;

    sh_sdk_speech_cache_key(spec, key);
    if (cache_dir && cache_dir[0]) {
        CreateDirectoryA(cache_dir, NULL);
        snprintf(cache_path, sizeof cache_path, "%s\\%s.wav", cache_dir, key);
        if (read_whole_file(cache_path, out_wav, out_len)) {
            if (cache_hit) *cache_hit = 1;
            return 1;
        }
    }

    if (g_synth_override) {
        if (!g_synth_override(spec, out_wav, out_len, why, why_len)) return 0;
    } else {
#ifdef SH_SPEECH_PURE
        if (!synth_fallback_wav(spec, out_wav, out_len)) {
            copyz(why, why_len, "out of memory synthesizing pure-mode speech WAV.");
            return 0;
        }
#else
        if (!synth_sapi_wav(spec, out_wav, out_len, why, why_len)) {
            /* Graceful fallback if a stripped Windows environment has no SAPI voices installed. */
            if (!synth_fallback_wav(spec, out_wav, out_len)) return 0;
            if (why && why_len) why[0] = 0;
        }
#endif
    }

    if (cache_path[0] && *out_wav && *out_len > 44) {
        (void)write_whole_file_atomic(cache_path, *out_wav, *out_len);
    }
    return 1;
}

int sh_sdk_speech_build(const char *salt, const char *name, const char *path, const char *text, size_t len,
                        const char *cache_dir, unsigned char **wav, size_t *wav_len, char *why, size_t why_len)
{
    sh_speech_spec spec;
    uint8_t *bytes = NULL;
    size_t n = 0;
    char said[300];
    int r;
    if (wav) *wav = NULL;
    if (wav_len) *wav_len = 0;
    if (why && why_len) why[0] = 0;
    if (!name) {
        if (salt) sh_sdk_speech_clear_mod(salt);
        return SH_LOOK_SAME;
    }
    if (!salt || !text || !wav || !wav_len || !sh_sdk_speech_is_decl(text, len)) return SH_LOOK_SAME;
    r = sh_sdk_speech_parse(path, text, len, &spec, why, why_len);
    if (r != SH_LOOK_CHANGED) return r;
    if (!sh_sdk_speech_bake(&spec, cache_dir, &bytes, &n, NULL, said, sizeof said) || !bytes || !n) {
        free(bytes);
        if (why && why_len)
            snprintf(why, why_len, "%s: Windows could not speak this line (%s); check that Windows has a voice "
                     "installed and press Refresh", path ? path : "", said[0] ? said : "no reason was given");
        return SH_LOOK_MISTAKE;
    }
    (void)sh_sdk_speech_register(salt, name, bytes, n);
    *wav = bytes;
    *wav_len = n;
    return SH_LOOK_CHANGED;
}

/* ---------------- In-memory baked speech registry ---------------- */

typedef struct speech_entry {
    char     salt[32];
    char     stem[160];
    uint8_t *wav;
    size_t   len;
} speech_entry;

static SRWLOCK g_speech_lock = SRWLOCK_INIT;
static speech_entry *g_entries = NULL;
static size_t g_nentries = 0, g_cap = 0;

static void norm_stem(const char *in, char *out, size_t cap)
{
    size_t i = 0, n;
    if (!out || !cap) return;
    out[0] = 0;
    if (!in) return;
    while (*in == '/' || *in == '\\') in++;
    if (!_strnicmp(in, "sounds/", 7)) in += 7;
    else if (!_strnicmp(in, "sound/", 6)) in += 6;
    else if (!_strnicmp(in, "audio/", 6)) in += 6;
    while (*in && i + 1 < cap) {
        char c = *in++;
        if (c == '\\') c = '/';
        out[i++] = (char)tolower((unsigned char)c);
    }
    out[i] = 0;
    n = i;
    if (n > 5 && !_stricmp(out + n - 5, ".decl")) out[n - 5] = 0;
    else if (n > 4 && !_stricmp(out + n - 4, ".wav")) out[n - 4] = 0;
}

int sh_sdk_speech_register(const char *salt, const char *stem, const uint8_t *wav, size_t len)
{
    char nsalt[32], nstem[160];
    uint8_t *copy;
    size_t i;
    if (!salt || !salt[0] || !stem || !stem[0] || !wav || len <= 44) return 0;
    copyz(nsalt, sizeof nsalt, salt);
    for (i = 0; nsalt[i]; i++) nsalt[i] = (char)tolower((unsigned char)nsalt[i]);
    norm_stem(stem, nstem, sizeof nstem);
    if (!nstem[0]) return 0;

    copy = (uint8_t *)malloc(len);
    if (!copy) return 0;
    memcpy(copy, wav, len);

    AcquireSRWLockExclusive(&g_speech_lock);
    for (i = 0; i < g_nentries; i++) {
        if (!strcmp(g_entries[i].salt, nsalt) && !strcmp(g_entries[i].stem, nstem)) {
            free(g_entries[i].wav);
            g_entries[i].wav = copy;
            g_entries[i].len = len;
            ReleaseSRWLockExclusive(&g_speech_lock);
            return 1;
        }
    }
    if (g_nentries == g_cap) {
        size_t ncap = g_cap ? g_cap * 2 : 16;
        speech_entry *grown = (speech_entry *)realloc(g_entries, ncap * sizeof *grown);
        if (!grown) {
            ReleaseSRWLockExclusive(&g_speech_lock);
            free(copy);
            return 0;
        }
        g_entries = grown;
        g_cap = ncap;
    }
    memset(&g_entries[g_nentries], 0, sizeof g_entries[g_nentries]);
    copyz(g_entries[g_nentries].salt, sizeof g_entries[g_nentries].salt, nsalt);
    copyz(g_entries[g_nentries].stem, sizeof g_entries[g_nentries].stem, nstem);
    g_entries[g_nentries].wav = copy;
    g_entries[g_nentries].len = len;
    g_nentries++;
    ReleaseSRWLockExclusive(&g_speech_lock);
    return 1;
}

int sh_sdk_speech_lookup(const char *salt, const char *stem, uint8_t **out_wav, size_t *out_len)
{
    char nsalt[32], nstem[160];
    size_t i;
    if (!out_wav || !out_len) return 0;
    *out_wav = NULL;
    *out_len = 0;
    if (!salt || !salt[0] || !stem || !stem[0]) return 0;
    copyz(nsalt, sizeof nsalt, salt);
    for (i = 0; nsalt[i]; i++) nsalt[i] = (char)tolower((unsigned char)nsalt[i]);
    norm_stem(stem, nstem, sizeof nstem);
    if (!nstem[0]) return 0;

    AcquireSRWLockShared(&g_speech_lock);
    for (i = 0; i < g_nentries; i++) {
        if (!strcmp(g_entries[i].salt, nsalt) && !strcmp(g_entries[i].stem, nstem)) {
            uint8_t *copy = (uint8_t *)malloc(g_entries[i].len);
            if (copy) {
                memcpy(copy, g_entries[i].wav, g_entries[i].len);
                *out_wav = copy;
                *out_len = g_entries[i].len;
            }
            ReleaseSRWLockShared(&g_speech_lock);
            return copy != NULL;
        }
    }
    ReleaseSRWLockShared(&g_speech_lock);
    return 0;
}

void sh_sdk_speech_clear_mod(const char *salt)
{
    char nsalt[32];
    size_t i, dst = 0;
    if (!salt || !salt[0]) return;
    copyz(nsalt, sizeof nsalt, salt);
    for (i = 0; nsalt[i]; i++) nsalt[i] = (char)tolower((unsigned char)nsalt[i]);

    AcquireSRWLockExclusive(&g_speech_lock);
    for (i = 0; i < g_nentries; i++) {
        if (!strcmp(g_entries[i].salt, nsalt)) {
            free(g_entries[i].wav);
        } else {
            if (dst != i) g_entries[dst] = g_entries[i];
            dst++;
        }
    }
    g_nentries = dst;
    ReleaseSRWLockExclusive(&g_speech_lock);
}

void sh_sdk_speech_reset(void)
{
    size_t i;
    AcquireSRWLockExclusive(&g_speech_lock);
    for (i = 0; i < g_nentries; i++) free(g_entries[i].wav);
    free(g_entries);
    g_entries = NULL;
    g_nentries = 0;
    g_cap = 0;
    ReleaseSRWLockExclusive(&g_speech_lock);
}
