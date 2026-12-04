/* soundpreview_queue_test.c -- exact rollback and ordering for the main-thread audio queue. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/backend/soundpreview.c"

static int failures;
static int kick_count;
static int overflow_logs;
static char prepared_sound[SP_NAME_CAP];

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

void backend_log(const char *msg)
{
    if (msg && strstr(msg, "queue full")) overflow_logs++;
}

int sh_imgpreview_has(int kind, const char *name)
{
    (void)kind;
    return name && name[0];
}

void sh_modsound_preview(const char *name)
{
    if (!name) CHECK(g_handle == 0);
    strcpy_s(prepared_sound, sizeof prepared_sound, name ? name : "");
}

static void *play_prepared(void *world, unsigned long long *handle, const char *name)
{
    CHECK(strcmp(prepared_sound, name) == 0);
    *handle = 17;
    return world;
}

uintptr_t sig_addr_by_name(const sig_result *results, size_t n, const char *name)
{
    (void)results; (void)n; (void)name;
    return 0;
}

uintptr_t glb_resolve(const uint8_t *module_base, const char *name, glb_status *out_status)
{
    (void)module_base; (void)name; (void)out_status;
    return 0;
}

static void buffer_ok(void *cmdsys, const char *text)
{
    (void)cmdsys;
    CHECK(strcmp(text, SP_CMD_NAME "\n") == 0);
    kick_count++;
}

static void buffer_fault(void *cmdsys, const char *text)
{
    (void)cmdsys; (void)text;
    kick_count++;
    RaiseException(0xE0000001u, 0, 0, NULL);
}

static const sp_item *queue_at(int logical_index)
{
    return &g_queue[(g_qhead + logical_index) % SP_QUEUE_MAX];
}

static void reset_queue(void)
{
    AcquireSRWLockExclusive(&g_qlock);
    memset(g_queue, 0, sizeof g_queue);
    g_qhead = 0;
    g_qcount = 0;
    ReleaseSRWLockExclusive(&g_qlock);
    kick_count = 0;
    overflow_logs = 0;
    g_cmdsys = (void *)1;
    g_cmd_registered = 1;
}

/* A cvar system holding the three sound settings, laid out as the registry reader expects. */
static __declspec(align(16)) unsigned char fake_cvar[3][0x100];
static unsigned char *fake_rows[3];
static __declspec(align(16)) unsigned char fake_system[0x40];
static const unsigned char *fake_slot;
static char console_log[1024];

static void fake_exec(void *cmdsys, const char *text)
{
    (void)cmdsys;
    strcat_s(console_log, sizeof console_log, text);
    strcat_s(console_log, sizeof console_log, "\n");
}
static void (*fake_cmd_vtbl[16])(void *, const char *);
static void *fake_cmd_object = fake_cmd_vtbl;

static void fake_setting(int i, const char *name, int value, const char *text)
{
    memset(fake_cvar[i], 0, sizeof fake_cvar[i]);
    *(const char **)(fake_cvar[i] + SH_IDCVAR_NAME) = name;
    *(int *)(fake_cvar[i] + SH_IDCVAR_VALUE_INT) = value;
    *(int *)(fake_cvar[i] + 0x08) = (int)strlen(text);
    *(const char **)(fake_cvar[i] + 0x10) = text;
    fake_rows[i] = fake_cvar[i];
}

static void check_settings_restored(void)
{
    fake_setting(0, "s_playSoundInBackground", 0, "0");
    fake_setting(1, "s_forceListener", 2, "2");
    fake_setting(2, "s_soloSound", 0, "player_music");
    *(unsigned char ***)(fake_system + CVARSYS_LIST_ARRAY_OFF) = fake_rows;
    *(unsigned *)(fake_system + CVARSYS_LIST_COUNT_OFF) = 3;
    fake_slot = fake_system;
    g_cvar_slot = (const uint8_t *)&fake_slot;
    fake_cmd_vtbl[0x48 / sizeof fake_cmd_vtbl[0]] = fake_exec;
    g_cmdsys = &fake_cmd_object;

    console_log[0] = '\0';
    CHECK(sp_enter_mode() == 1);
    CHECK(strcmp(console_log, "s_playSoundInBackground 1\n") == 0);
    /* While previewing the engine moves solo and the listener; leaving puts the player's back. */
    fake_setting(2, "s_soloSound", 0, "preview_sound");
    console_log[0] = '\0';
    sp_leave_mode();
    CHECK(strcmp(console_log, "s_soloSound \"player_music\"\ns_forceListener 2\n"
                              "s_playSoundInBackground 0\n") == 0);
    console_log[0] = '\0';
    sp_leave_mode();                                   /* already off: nothing more is written */
    CHECK(console_log[0] == '\0');

    /* Settings that cannot be read are never overwritten. */
    *(unsigned *)(fake_system + CVARSYS_LIST_COUNT_OFF) = 2;
    CHECK(sp_enter_mode() == 0);
    CHECK(console_log[0] == '\0' && g_mode_on == 0);
    g_cvar_slot = NULL;
    g_cmdsys = (void *)1;
}

static void check_refusals(void)
{
    char *why;
    g_preview = NULL;
    CHECK(sh_soundpreview_play("any") == 0);
    why = sh_soundpreview_refusal();
    CHECK(why && strstr(why, "not available") != NULL);
    sh_iface_text_free(why);
    g_preview = (snd_preview_fn)1;
    g_slot = NULL;                                     /* no sound world: not in a map */
    CHECK(sh_soundpreview_play("any") == 0);
    why = sh_soundpreview_refusal();
    CHECK(why && strcmp(why, WHY_NO_MAP) == 0);
    sh_iface_text_free(why);
    CHECK(sh_soundpreview_play("") == 0);
    g_preview = NULL;
}

static void check_bank_prepared_on_drain(void)
{
    static const char name[] = "mods/preview/preview_bell";
    void *world = &g_slot;
    reset_queue();
    g_slot = (const uint8_t *)&world;
    g_buffer_cmd = buffer_ok;
    g_preview = play_prepared;
    g_stop_bound = g_mode_on = 1;
    CHECK(sh_soundpreview_play(name) == 1 && !prepared_sound[0]);
    sp_drain_cmd();
    CHECK(g_handle == 17 && strcmp(prepared_sound, name) == 0);
    g_session = 1;
    sh_soundpreview_stop();
    sp_drain_cmd();
    CHECK(!prepared_sound[0] && !g_handle);
    CHECK(sh_soundpreview_play(name) == 1);
    sp_drain_cmd();
    CHECK(g_handle == 17);
    g_mode_on = 0;
    sh_soundpreview_set_session(0);
    sp_drain_cmd();
    CHECK(!g_session && !prepared_sound[0] && !g_handle);
    g_slot = NULL;
    g_preview = NULL;
    g_handle = 0;
    g_handle_world = NULL;
    g_stop_bound = g_mode_on = 0;
}

static float last_fade_vol_db = 999.0f;
static float last_fade_pitch_semi = 999.0f;
static int   fade_vol_calls = 0;
static int   fade_pitch_calls = 0;

static int fake_fade_volume(void *world, unsigned long long handle, float db, float secs)
{
    (void)world; (void)handle; (void)secs;
    last_fade_vol_db = db;
    fade_vol_calls++;
    return 1;
}

static int fake_fade_pitch(void *world, unsigned long long handle, float semi, float secs)
{
    (void)world; (void)handle; (void)secs;
    last_fade_pitch_semi = semi;
    fade_pitch_calls++;
    return 1;
}

static void check_params_and_coalescing(void)
{
    static uint8_t fake_world[0x2000];
    static uint8_t fake_emitter[0x100];
    static uint8_t *fake_emitters[2];
    const unsigned long long h = (1ULL << 32) | 42ULL;

    memset(fake_world, 0, sizeof fake_world);
    memset(fake_emitter, 0, sizeof fake_emitter);
    *(const char **)(fake_emitter + SP_EMIT_NAME) = "preview";
    *(unsigned long long *)(fake_emitter + SP_EMIT_HANDLE) = h;
    fake_emitters[1] = fake_emitter;
    *(uint8_t ***)(fake_world + SP_WORLD_EMITTERS) = fake_emitters;
    *(int *)(fake_world + SP_WORLD_EMIT_COUNT) = 2;

    void *world_ptr = fake_world;
    reset_queue();
    g_slot = (const uint8_t *)&world_ptr;
    g_buffer_cmd = buffer_ok;
    g_fade_volume = fake_fade_volume;
    g_fade_pitch = fake_fade_pitch;
    fake_cmd_vtbl[0x48 / sizeof fake_cmd_vtbl[0]] = fake_exec;
    g_cmdsys = &fake_cmd_object;
    console_log[0] = '\0';

    /* Rapid parameter updates coalesce to one queue slot. */
    sh_soundpreview_set_params(0.5f, 1.5f);
    sh_soundpreview_set_params(0.25f, 0.5f);
    sh_soundpreview_set_params(0.0f, 1.0f);
    CHECK(g_qcount == 1);
    CHECK(queue_at(0)->op == SP_OP_PARAMS);
    CHECK(queue_at(0)->volume == 0.0f && queue_at(0)->speed == 1.0f);

    /* Unlocking preview emitter renames it from "preview" to "sh_preview" and solos on that name. */
    sp_unlock_preview_volume(fake_world, h);
    CHECK(strcmp(*(const char **)(fake_emitter + SP_EMIT_NAME), "sh_preview") == 0);
    CHECK(strstr(console_log, "s_soloSound \"sh_preview\"") != NULL);

    /* Draining SP_OP_PARAMS while a handle is active applies FadeVolume (dB) and FadePitch (semitones). */
    g_handle = h;
    g_handle_world = fake_world;
    fade_vol_calls = fade_pitch_calls = 0;
    sp_drain_cmd();
    CHECK(fade_vol_calls == 1 && last_fade_vol_db <= -90.0f);
    CHECK(fade_pitch_calls == 1 && last_fade_pitch_semi > -0.01f && last_fade_pitch_semi < 0.01f);

    sh_soundpreview_set_params(0.5f, 0.5f);
    sp_drain_cmd();
    CHECK(fade_vol_calls == 2 && last_fade_vol_db < -5.9f && last_fade_vol_db > -6.1f);
    CHECK(fade_pitch_calls == 2 && last_fade_pitch_semi < -11.9f && last_fade_pitch_semi > -12.1f);

    g_handle = 0;
    g_handle_world = NULL;
    g_fade_volume = NULL;
    g_fade_pitch = NULL;
    g_slot = NULL;
    g_volume = 1.0f;
    g_speed = 1.0f;
}

int main(void)
{
    reset_queue();
    g_buffer_cmd = buffer_fault;
    CHECK(sp_post(SP_OP_PLAY, "failed") == 0);
    CHECK(g_qcount == 0);

    g_buffer_cmd = buffer_ok;
    CHECK(sp_post(SP_OP_PLAY, "next") == 1);
    CHECK(g_qcount == 1);
    CHECK(strcmp(queue_at(0)->name, "next") == 0);

    g_buffer_cmd = buffer_fault;
    CHECK(sp_post(SP_OP_STOP, NULL) == 0);
    CHECK(g_qcount == 1);
    CHECK(queue_at(0)->op == SP_OP_PLAY);
    CHECK(strcmp(queue_at(0)->name, "next") == 0);

    reset_queue();
    g_buffer_cmd = buffer_ok;
    for (int i = 0; i < SP_QUEUE_MAX; ++i) {
        char name[32];
        _snprintf_s(name, sizeof name, _TRUNCATE, "sound-%d", i);
        CHECK(sp_post(SP_OP_PLAY, name) == 1);
    }
    CHECK(g_qcount == SP_QUEUE_MAX);
    g_buffer_cmd = buffer_fault;
    CHECK(sp_post(SP_OP_PLAY, "refused-overflow") == 0);
    CHECK(g_qcount == SP_QUEUE_MAX);
    CHECK(strcmp(queue_at(0)->name, "sound-0") == 0);
    CHECK(strcmp(queue_at(SP_QUEUE_MAX - 1)->name, "sound-7") == 0);
    CHECK(overflow_logs == 0);

    g_buffer_cmd = buffer_ok;
    CHECK(sp_post(SP_OP_PLAY, "accepted-overflow") == 1);
    CHECK(g_qcount == SP_QUEUE_MAX);
    CHECK(strcmp(queue_at(0)->name, "sound-1") == 0);
    CHECK(strcmp(queue_at(SP_QUEUE_MAX - 1)->name, "accepted-overflow") == 0);
    CHECK(overflow_logs == 1);

    {
        char too_long[SP_NAME_CAP + 1];
        memset(too_long, 'x', sizeof too_long - 1);
        too_long[sizeof too_long - 1] = '\0';
        int before_count = g_qcount;
        int before_kicks = kick_count;
        CHECK(sp_post(SP_OP_PLAY, too_long) == 0);
        CHECK(g_qcount == before_count);
        CHECK(kick_count == before_kicks);
    }

    check_settings_restored();
    check_refusals();
    check_bank_prepared_on_drain();
    check_params_and_coalescing();

    if (failures) {
        fprintf(stderr, "%d sound queue test(s) failed\n", failures);
        return 1;
    }
    puts("sound preview queue tests passed");
    return 0;
}
