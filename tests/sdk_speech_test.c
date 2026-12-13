/* sdk_speech_test.c -- Phase 5 Lane A3 tests:
 *   1. `type speech` decl parser (all fields, defaults, error diagnostics).
 *   2. Deterministic SHA-256 cache key + atomic disk cache hit on warm Refresh.
 *   3. Real Windows SAPI 5 PCM WAV bake + `sh_audio_decode` waveform verification.
 *   4. Runtime `audio.play_speech(...)` playback through `audio_mixer` with zero runtime TTS. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "sdk_speech.h"
#include "modlook.h"
#include "audio_decode.h"
#include "audio_mixer.h"
#include "script/script_runtime.h"
#include "script/script_api_common.h"
#include "script/api/audio/script_api_audio.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void test_speech_parser(void)
{
    static const char k_valid[] =
        "{\n"
        "  type speech\n"
        "  text \"Welcome to the arena, Slayer.\"\n"
        "  voice \"David\"\n"
        "  rate 2\n"
        "  pitch -3\n"
        "  volume 85\n"
        "  sample_rate 24000\n"
        "}\n";
    static const char k_bad_range[] =
        "{\n"
        "  type speech\n"
        "  text \"Too fast\"\n"
        "  rate 42\n"
        "}\n";
    static const char k_not_speech[] =
        "{\n"
        "  edit = { minDamage = 10; }\n"
        "}\n";

    sh_speech_spec sp;
    char why[256] = {0};

    CHECK(sh_sdk_speech_is_decl(k_valid, strlen(k_valid)) == 1);
    CHECK(sh_sdk_speech_is_decl(k_not_speech, strlen(k_not_speech)) == 0);

    CHECK(sh_sdk_speech_parse("sounds/intro.decl", k_valid, strlen(k_valid), &sp, why, sizeof why) == SH_LOOK_CHANGED);
    CHECK(strcmp(sp.text, "Welcome to the arena, Slayer.") == 0);
    CHECK(strcmp(sp.voice, "David") == 0);
    CHECK(sp.rate == 2);
    CHECK(sp.pitch == -3);
    CHECK(sp.volume == 85);
    CHECK(sp.sample_rate == 24000);

    CHECK(sh_sdk_speech_parse("sounds/bad.decl", k_bad_range, strlen(k_bad_range), &sp, why, sizeof why) == SH_LOOK_MISTAKE);
    CHECK(strstr(why, "rate") != NULL);

    CHECK(sh_sdk_speech_parse("sounds/other.decl", k_not_speech, strlen(k_not_speech), &sp, why, sizeof why) == SH_LOOK_SAME);
    printf("[ok] speech_parser\n");
}

static void test_sapi_bake_and_cache(void)
{
    sh_speech_spec sp;
    char key1[65], key2[65], why[256] = {0};
    char cache_dir[MAX_PATH];
    uint8_t *wav1 = NULL, *wav2 = NULL;
    size_t len1 = 0, len2 = 0;
    int hit1 = -1, hit2 = -1;
    sh_audio_pcm pcm;
    int dec;

    memset(&sp, 0, sizeof sp);
    snprintf(sp.text, sizeof sp.text, "Rip and tear.");
    sp.rate = 0;
    sp.pitch = 0;
    sp.volume = 100;
    sp.sample_rate = 24000;

    sh_sdk_speech_cache_key(&sp, key1);
    sp.rate = 1;
    sh_sdk_speech_cache_key(&sp, key2);
    CHECK(strcmp(key1, key2) != 0);
    sp.rate = 0;
    sh_sdk_speech_cache_key(&sp, key2);
    CHECK(strcmp(key1, key2) == 0);

    GetTempPathA(MAX_PATH, cache_dir);
    strncat_s(cache_dir, sizeof cache_dir, "sh_speech_test_cache", _TRUNCATE);
    CreateDirectoryA(cache_dir, NULL);
    /* Clear any prior run's cached file for this key */
    {
        char oldf[MAX_PATH + 80];
        snprintf(oldf, sizeof oldf, "%s\\%s.wav", cache_dir, key1);
        DeleteFileA(oldf);
    }

    /* Cold bake (real Windows SAPI 5) */
    CHECK(sh_sdk_speech_bake(&sp, cache_dir, &wav1, &len1, &hit1, why, sizeof why) == 1);
    CHECK(hit1 == 0);
    CHECK(wav1 != NULL && len1 > 44);
    CHECK(memcmp(wav1, "RIFF", 4) == 0 && memcmp(wav1 + 8, "WAVE", 4) == 0);

    /* Verify audio_decode decodes the baked SAPI WAV into valid float32 PCM */
    memset(&pcm, 0, sizeof pcm);
    dec = sh_audio_decode(wav1, len1, &pcm);
    CHECK(dec == SH_AUDIO_DECODE_OK);
    CHECK(pcm.channels == 1 && pcm.sample_rate == 24000 && pcm.frame_count > 1000);
    free(pcm.samples);

    /* Warm bake: MUST be an instant disk cache hit with byte-identical WAV */
    CHECK(sh_sdk_speech_bake(&sp, cache_dir, &wav2, &len2, &hit2, why, sizeof why) == 1);
    CHECK(hit2 == 1);
    CHECK(len2 == len1 && memcmp(wav1, wav2, len1) == 0);

    /* Register in memory and verify lookup normalization */
    sh_sdk_speech_reset();
    CHECK(sh_sdk_speech_register("spch0001", "sounds/intro.decl", wav1, len1) == 1);
    {
        uint8_t *got = NULL;
        size_t glen = 0;
        CHECK(sh_sdk_speech_lookup("spch0001", "intro", &got, &glen) == 1);
        CHECK(glen == len1 && memcmp(got, wav1, len1) == 0);
        free(got);
        CHECK(sh_sdk_speech_lookup("spch0001", "intro.wav", &got, &glen) == 1);
        free(got);
    }

    free(wav1);
    free(wav2);
    {
        char oldf[MAX_PATH + 80];
        snprintf(oldf, sizeof oldf, "%s\\%s.wav", cache_dir, key1);
        DeleteFileA(oldf);
        RemoveDirectoryA(cache_dir);
    }
    printf("[ok] sapi_bake_and_cache\n");
}

static uint32_t g_fake_pid = 700;
static int fake_ensure_ready(void) { return 1; }
static uint32_t fake_post_event(uint32_t ev, uint64_t obj) { (void)ev; (void)obj; return ++g_fake_pid; }
static int fake_stop_playing(uint32_t pid, int fade) { (void)pid; (void)fade; return 1; }
static int fake_reg(uint64_t o, uint32_t f) { (void)o; (void)f; return 1; }
static int fake_unreg(uint64_t o) { (void)o; return 1; }
static int fake_setpos(uint64_t o, const float p[3], const float f[3], const float u[3]) { (void)o; (void)p; (void)f; (void)u; return 1; }

static const char k_lua_speech[] =
    "api = 1\n"
    "ok_v_id, v_id = audio.play_speech('intro', { volume = 0.75 })\n"
    "v_playing = audio.is_voice_playing(v_id)\n"
    "ok_v_miss, v_miss = audio.play_speech('does_not_exist')\n"
    "ok_v_dyn, v_dyn = audio.speak('Alert [pause 200] [pitch +4]incoming[/pitch]!', { rate = 1, tone = -1, volume = 0.8 })\n"
    "assert(ok_v_dyn and ok_v_id and not ok_v_miss)\n"
    "v_mod = audio.set_voice_pitch(v_dyn, 1.25)\n";

static int mem_list(void *c, const char *salt, sh_script_file_fn fn, void *fc)
{
    (void)c;
    if (salt && strcmp(salt, "spch0001") == 0) { fn(fc, "main.lua"); return 1; }
    return 0;
}
static int mem_read(void *c, const char *salt, const char *rel, char **t, size_t *l)
{
    (void)c;
    if (salt && strcmp(salt, "spch0001") == 0 && rel && strcmp(rel, "main.lua") == 0) {
        size_t n = strlen(k_lua_speech);
        char *b = (char *)malloc(n + 1);
        if (!b) return -1;
        memcpy(b, k_lua_speech, n + 1);
        *t = b; *l = n;
        return 1;
    }
    return 0;
}
static void mem_rel(void *c, char *t) { (void)c; free(t); }

static void test_lua_play_speech(void)
{
    sh_audio_mixer_backend mb = { fake_ensure_ready, fake_post_event, fake_stop_playing, fake_reg, fake_unreg, fake_setpos };
    sh_script_engine eng;
    sh_script_mod_desc mod;
    sh_script_source src;

    memset(&eng, 0, sizeof eng);
    sh_audio_mixer_reset();
    sh_audio_mixer_set_backend(&mb);
    sh_script_api_set_engine(&eng);
    sh_script_api_register();
    sh_script_audio_register();

    memset(&mod, 0, sizeof mod);
    mod.name = "SpeechTest";
    mod.salt = "spch0001";
    memset(&src, 0, sizeof src);
    src.list = mem_list;
    src.read = mem_read;
    src.release = mem_rel;

    CHECK(sh_script_map_start(&mod, 1, &src, 1, 0.0) == 1);
    CHECK(sh_audio_mixer_active_count() == 2);

    sh_script_map_close(1);
    sh_audio_mixer_reset();
    sh_sdk_speech_reset();
    CHECK(sh_audio_mixer_active_count() == 0);
    printf("[ok] lua_play_speech\n");
}

static void test_inline_modulation_xml(void)
{
    char xml[512];
    sh_sdk_speech_format_xml(
        "Hello [pause 300][rate -2][pitch +4]world & <friends>[/pitch][/rate] [emph]now!",
        -1, xml, sizeof xml);
    CHECK(strcmp(xml,
        "<pitch absmiddle=\"-1\">Hello <silence msec=\"300\"/>"
        "<rate absspeed=\"-2\"><pitch absmiddle=\"4\">world &amp; &lt;friends&gt;</pitch></rate> "
        "<emph>now!</emph></pitch>") == 0);
    printf("[ok] inline_modulation_xml\n");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_speech_parser();
    test_inline_modulation_xml();
    test_sapi_bake_and_cache();
    test_lua_play_speech();
    if (g_fail) {
        printf("sdk_speech_test: FAILED\n");
        return 1;
    }
    printf("sdk_speech_test: ok\n");
    return 0;
}
