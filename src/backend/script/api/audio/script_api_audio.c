/* script_api_audio.c -- Wwise Audio, Music, AkAudioInput PCM software mixer & WAV playback.
 * Strictly map-isolated: every playing ID, software-mixed voice, and custom game object
 * registered by Lua is tracked and torn down on map_end (sh_script_audio_reset).
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_audio.h"
#include "../../script_api_common.h"
#include "../../../audio_decode.h"
#include "../../../audio_mixer.h"
#include "../../../audio_sysbank.h"
#include "../../../sdk_speech.h"

#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#include "../../../modserve.h"
#include "../../../modbundle.h"   /* sh_mb_sound_event: a mod's own event as its served bank holds it */
#endif

#define TRACKED_PLAYING_MAX 256
#define TRACKED_OBJ_MAX     64

typedef struct ent_voice_link {
    uint32_t voice_id;
    uint32_t spawn_id;
} ent_voice_link;

static const sh_script_audio_engine *g_ae;
static int            g_audio_registered;
static uint32_t       g_tracked_playing[TRACKED_PLAYING_MAX];
static int            g_ntracked_playing;
static uint64_t       g_tracked_objs[TRACKED_OBJ_MAX];
static int            g_ntracked_objs;
static ent_voice_link g_ent_voices[SH_AUDIO_MIXER_MAX_VOICES];
static int            g_nent_voices;
static void         **g_pcm_cb_slots; /* [0]=Execute, [1]=GetFormat, [2]=GetGain */
static int            g_pcm_cb_owned;
static int            g_sysbank_loaded;

static int mixer_ensure_ready(void);
static uint32_t mixer_post_event(uint32_t event_id, uint64_t game_obj);
static int mixer_stop_playing(uint32_t playing_id, int fade_ms);
static int mixer_register_obj(uint64_t game_obj, uint32_t flags);
static int mixer_unregister_obj(uint64_t game_obj);
static int mixer_set_position(uint64_t game_obj, const float pos[3], const float fwd[3], const float up[3]);

static const sh_audio_mixer_backend k_mixer_backend = {
    mixer_ensure_ready,
    mixer_post_event,
    mixer_stop_playing,
    mixer_register_obj,
    mixer_unregister_obj,
    mixer_set_position
};

void sh_script_audio_set_engine(const sh_script_audio_engine *engine)
{
    g_ae = engine;
    g_sysbank_loaded = 0;
    sh_audio_mixer_set_backend(engine ? &k_mixer_backend : NULL);
}

static void track_playing(uint32_t pid)
{
    int i;
    if (!pid) return;
    for (i = 0; i < g_ntracked_playing; i++) if (g_tracked_playing[i] == pid) return;
    if (g_ntracked_playing < TRACKED_PLAYING_MAX) {
        g_tracked_playing[g_ntracked_playing++] = pid;
    } else {
        memmove(&g_tracked_playing[0], &g_tracked_playing[1],
                (TRACKED_PLAYING_MAX - 1) * sizeof(uint32_t));
        g_tracked_playing[TRACKED_PLAYING_MAX - 1] = pid;
    }
}

static void untrack_playing(uint32_t pid)
{
    int i;
    for (i = 0; i < g_ntracked_playing; i++) {
        if (g_tracked_playing[i] == pid) {
            g_tracked_playing[i] = g_tracked_playing[--g_ntracked_playing];
            return;
        }
    }
}

static int is_tracked_obj(uint64_t id)
{
    int i;
    for (i = 0; i < g_ntracked_objs; i++) if (g_tracked_objs[i] == id) return 1;
    return 0;
}

static void track_obj(uint64_t id)
{
    if (is_tracked_obj(id)) return;
    if (g_ntracked_objs < TRACKED_OBJ_MAX) g_tracked_objs[g_ntracked_objs++] = id;
}

static void untrack_obj(uint64_t id)
{
    int i;
    for (i = 0; i < g_ntracked_objs; i++) {
        if (g_tracked_objs[i] == id) {
            g_tracked_objs[i] = g_tracked_objs[--g_ntracked_objs];
            return;
        }
    }
}

int sh_script_audio_set_pcm_callbacks(void *execute_fn, void *format_fn, void *gain_fn)
{
    if (!g_pcm_cb_slots) return 0;
    g_pcm_cb_slots[0] = execute_fn;
    g_pcm_cb_slots[1] = format_fn;
    g_pcm_cb_slots[2] = gain_fn;
    g_pcm_cb_owned = (execute_fn || format_fn || gain_fn) ? 1 : 0;
    return 1;
}

static int load_sysbank_now(void)
{
    size_t bnk_size = 0;
    const uint8_t *bnk = sh_audio_sysbank_bytes(&bnk_size);
    if (!g_ae || !g_ae->load_bank_mem || !bnk || bnk_size == 0) return 0;
    if (!g_ae->load_bank_mem(bnk, (uint32_t)bnk_size, SH_AUDIO_SYSBANK_ID))
        return 0;
    g_sysbank_loaded = 1;
    return 1;
}

static int mixer_ensure_ready(void)
{
    int avail;
    if (!g_ae) return 0;
    avail = g_ae->pcm_available ? g_ae->pcm_available() : (g_pcm_cb_slots != NULL);
    if (!avail) return 0;

    if (!g_sysbank_loaded && g_ae->load_bank_mem) {
        if (!load_sysbank_now()) return 0;
    }

    if (g_pcm_cb_slots) {
        sh_script_audio_set_pcm_callbacks(
            (void *)(uintptr_t)sh_audio_mixer_ak_execute,
            (void *)(uintptr_t)sh_audio_mixer_ak_get_format,
            (void *)(uintptr_t)sh_audio_mixer_ak_get_gain);
    }
    return 1;
}

static uint32_t mixer_post_event(uint32_t event_id, uint64_t game_obj)
{
    uint32_t pid;
    if (!g_ae || !g_ae->post_event) return 0;
    pid = g_ae->post_event(event_id, game_obj);
    /* Recover cleanly if Wwise restarted (s_restart) and dropped our in-memory bank. */
    if (!pid && g_sysbank_loaded && g_ae->load_bank_mem) {
        if (load_sysbank_now())
            pid = g_ae->post_event(event_id, game_obj);
    }
    return pid;
}

static int mixer_stop_playing(uint32_t playing_id, int fade_ms)
{
    return (g_ae && g_ae->stop_playing) ? g_ae->stop_playing(playing_id, fade_ms) : 0;
}

static int mixer_register_obj(uint64_t game_obj, uint32_t flags)
{
    return (g_ae && g_ae->register_obj) ? g_ae->register_obj(game_obj, flags) : 0;
}

static int mixer_unregister_obj(uint64_t game_obj)
{
    return (g_ae && g_ae->unregister_obj) ? g_ae->unregister_obj(game_obj) : 0;
}

static int mixer_set_position(uint64_t game_obj, const float pos[3], const float fwd[3], const float up[3])
{
    return (g_ae && g_ae->set_position) ? g_ae->set_position(game_obj, pos, fwd, up) : 0;
}

static void track_ent_voice(uint32_t voice_id, uint32_t spawn_id)
{
    int i;
    if (!voice_id || spawn_id == SH_SCRIPT_SPAWN_ID_NONE) return;
    for (i = 0; i < g_nent_voices; i++) {
        if (g_ent_voices[i].voice_id == voice_id) {
            g_ent_voices[i].spawn_id = spawn_id;
            return;
        }
    }
    if (g_nent_voices < SH_AUDIO_MIXER_MAX_VOICES) {
        g_ent_voices[g_nent_voices].voice_id = voice_id;
        g_ent_voices[g_nent_voices].spawn_id = spawn_id;
        g_nent_voices++;
    }
}

void sh_script_audio_tick(void)
{
    const sh_script_engine *se = sh_script_api_engine();
    int i = 0;
    sh_audio_mixer_reclaim();
    while (i < g_nent_voices) {
        if (!sh_audio_mixer_is_playing(g_ent_voices[i].voice_id)) {
            g_ent_voices[i] = g_ent_voices[--g_nent_voices];
            continue;
        }
        if (se && se->resolve && se->origin) {
            void *ent = se->resolve(g_ent_voices[i].spawn_id);
            float pos[3];
            if (ent && se->origin(ent, pos))
                (void)sh_audio_mixer_set_voice_position(g_ent_voices[i].voice_id, pos);
        }
        i++;
    }
}

void sh_script_audio_reset(void)
{
    int i;
    g_nent_voices = 0;
    /* Tear down all software-mixed voices, their Wwise playing IDs, and temp 3D game objects first. */
    sh_audio_mixer_reset();
    if (g_ae && g_ae->stop_playing) {
        for (i = 0; i < g_ntracked_playing; i++)
            g_ae->stop_playing(g_tracked_playing[i], 100);
    }
    g_ntracked_playing = 0;
    if (g_ae && g_ae->unregister_obj) {
        for (i = 0; i < g_ntracked_objs; i++)
            g_ae->unregister_obj(g_tracked_objs[i]);
    }
    g_ntracked_objs = 0;
    if (g_pcm_cb_owned && g_pcm_cb_slots) {
        g_pcm_cb_slots[0] = NULL;
        g_pcm_cb_slots[1] = NULL;
        g_pcm_cb_slots[2] = NULL;
        g_pcm_cb_owned = 0;
    }
}

void sh_script_audio_to_wwise_pos(const float pos[3], const float fwd[3], const float up[3], float out_sp[9])
{
    /* DOOM 2016 maps idTech right-handed Z-up (x, y, z) to Wwise left-handed Y-up as (x, z, y)
     * across position, forward, and top (verified in PlaceListener VK 0x14185EA20 and emitter
     * SetPosition VK 0x141855BE0). */
    out_sp[0] = pos[0]; out_sp[1] = pos[2]; out_sp[2] = pos[1];
    out_sp[3] = fwd[0]; out_sp[4] = fwd[2]; out_sp[5] = fwd[1];
    out_sp[6] = up[0];  out_sp[7] = up[2];  out_sp[8] = up[1];
}

uint64_t sh_script_audio_entity_obj_id(int32_t ent_num)
{
    if (ent_num < 0 || ent_num == 0x3FFF || ent_num == 0x4000) return SH_AUDIO_GAMEOBJ_GLOBAL;
    if (ent_num == 0) return SH_AUDIO_GAMEOBJ_ENT0;
    return (uint64_t)(uint32_t)ent_num;
}

static uint64_t resolve_entity_obj(void *ent)
{
    uint64_t id;
    if (!ent || !g_ae || !g_ae->entity_game_obj) return SH_AUDIO_GAMEOBJ_GLOBAL;
    id = g_ae->entity_game_obj(ent);
    if (id == 0) id = SH_AUDIO_GAMEOBJ_ENT0;
    if (id == SH_AUDIO_GAMEOBJ_ENT0 && !is_tracked_obj(id) && g_ae->register_obj) {
        if (g_ae->register_obj(id, 1)) track_obj(id);
    }
    return id;
}

static uint64_t opt_game_obj(lua_State *L, int idx, const char *call)
{
    int t = lua_type(L, idx);
    if (t == LUA_TNONE || t == LUA_TNIL) return SH_AUDIO_GAMEOBJ_GLOBAL;
    if (t == LUA_TNUMBER) return (uint64_t)lua_tointeger(L, idx);
    return resolve_entity_obj(sh_script_api_entity(L, idx, call, NULL));
}

static int l_audio_id(lua_State *L)
{
    const char *s = luaL_checkstring(L, 1);
    uint32_t id = (g_ae && g_ae->id_from_string && s) ? g_ae->id_from_string(s) : 0;
    lua_pushinteger(L, (lua_Integer)id);
    return 1;
}

static int l_audio_post_event(lua_State *L)
{
    uint32_t ev_id = 0;
    uint64_t obj;
    uint32_t pid = 0;
    if (lua_type(L, 1) == LUA_TNUMBER) {
        ev_id = (uint32_t)lua_tointeger(L, 1);
    } else if (lua_isuserdata(L, 1)) {
        /* native("<event>"): DOOM's own event of that name, whatever the mod's bank holds */
        const char *name = luaL_tolstring(L, 1, NULL);
        if (g_ae && g_ae->id_from_string) ev_id = g_ae->id_from_string(name);
        lua_pop(L, 1);
    } else {
        /* a name: the mod's own bank's event when it holds one of that name, else DOOM's */
        const char *name = luaL_checkstring(L, 1), *salt = sh_script_salt(L);
        uint32_t own;
        if (g_ae && g_ae->id_from_string) ev_id = g_ae->id_from_string(name);
        if (ev_id && salt && salt[0] && g_ae->own_event && (own = g_ae->own_event(salt, ev_id)) != 0) ev_id = own;
    }
    obj = opt_game_obj(L, 2, "audio.post_event");
    if (ev_id && g_ae && g_ae->post_event) {
        pid = g_ae->post_event(ev_id, obj);
        if (pid) track_playing(pid);
    }
    lua_pushinteger(L, (lua_Integer)pid);
    return 1;
}

static int l_audio_stop_playing(lua_State *L)
{
    uint32_t pid = (uint32_t)luaL_checkinteger(L, 1);
    int fade_ms = (int)luaL_optinteger(L, 2, 0);
    int ok = 0;
    if (fade_ms < 0) fade_ms = 0;
    if (pid && g_ae && g_ae->stop_playing) ok = g_ae->stop_playing(pid, fade_ms);
    if (ok) untrack_playing(pid);
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_stop_all(lua_State *L)
{
    uint64_t obj = opt_game_obj(L, 1, "audio.stop_all");
    int ok = (g_ae && g_ae->stop_all) ? g_ae->stop_all(obj) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_set_rtpc(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    float val = (float)luaL_checknumber(L, 2);
    uint64_t obj = opt_game_obj(L, 3, "audio.set_rtpc");
    int fade_ms = (int)luaL_optinteger(L, 4, 0);
    int ok;
    if (fade_ms < 0) fade_ms = 0;
    ok = (g_ae && g_ae->set_rtpc) ? g_ae->set_rtpc(name, val, obj, fade_ms) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_set_state(lua_State *L)
{
    uint32_t gid = 0, sid = 0;
    int ok = 0;
    if (lua_type(L, 1) == LUA_TNUMBER) gid = (uint32_t)lua_tointeger(L, 1);
    else if (g_ae && g_ae->id_from_string) gid = g_ae->id_from_string(luaL_checkstring(L, 1));
    if (lua_type(L, 2) == LUA_TNUMBER) sid = (uint32_t)lua_tointeger(L, 2);
    else if (g_ae && g_ae->id_from_string) sid = g_ae->id_from_string(luaL_checkstring(L, 2));
    if (gid && sid && g_ae && g_ae->set_state) ok = g_ae->set_state(gid, sid);
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_set_switch(lua_State *L)
{
    const char *grp = luaL_checkstring(L, 1);
    const char *st  = luaL_checkstring(L, 2);
    uint64_t obj = opt_game_obj(L, 3, "audio.set_switch");
    int ok = (g_ae && g_ae->set_switch) ? g_ae->set_switch(grp, st, obj) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_register_obj(lua_State *L)
{
    uint64_t id = (uint64_t)luaL_checkinteger(L, 1);
    uint32_t flags = (uint32_t)luaL_optinteger(L, 2, 0);
    int ok = (g_ae && g_ae->register_obj) ? g_ae->register_obj(id, flags) : 0;
    if (ok) track_obj(id);
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_unregister_obj(lua_State *L)
{
    uint64_t id = (uint64_t)luaL_checkinteger(L, 1);
    int ok = (g_ae && g_ae->unregister_obj) ? g_ae->unregister_obj(id) : 0;
    if (ok) untrack_obj(id);
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_set_position(lua_State *L)
{
    uint64_t obj = opt_game_obj(L, 1, "audio.set_position");
    float pos[3], fwd[3] = { 1.0f, 0.0f, 0.0f }, up[3] = { 0.0f, 0.0f, 1.0f };
    sh_script_api_check_vec(L, 2, "audio.set_position", "pos", pos);
    if (!lua_isnoneornil(L, 3)) sh_script_api_check_vec(L, 3, "audio.set_position", "forward", fwd);
    if (!lua_isnoneornil(L, 4)) sh_script_api_check_vec(L, 4, "audio.set_position", "up", up);
    lua_pushboolean(L, (g_ae && g_ae->set_position) ? g_ae->set_position(obj, pos, fwd, up) : 0);
    return 1;
}

static int l_audio_pcm_available(lua_State *L)
{
    int avail = (g_ae && g_ae->pcm_available) ? g_ae->pcm_available() : (g_pcm_cb_slots != NULL);
    lua_pushboolean(L, avail);
    return 1;
}

static void apply_entity_3d_opt(void *ent, sh_audio_play_opts *opts, uint32_t *out_spawn_id)
{
    const sh_script_engine *se = sh_script_api_engine();
    if (out_spawn_id) *out_spawn_id = SH_SCRIPT_SPAWN_ID_NONE;
    opts->is_3d = 1;
    /* Props, logic nodes, and lights are often unregistered in Wwise's game-object registry.
     * Prefer a mixer-owned 3D game object placed at the entity's live position and track it each tick. */
    if (se && se->origin && se->origin(ent, opts->pos)) {
        opts->has_pos = 1;
        opts->game_obj = 0;
        if (out_spawn_id && se->spawn_id)
            *out_spawn_id = se->spawn_id(ent);
    } else {
        opts->game_obj = resolve_entity_obj(ent);
    }
}

static int l_audio_play_wav(lua_State *L)
{
    const char *path = sh_script_api_check_text(L, 1, "audio.play_wav", "path", 240);
    const char *salt = sh_script_salt(L);
    sh_audio_play_opts opts;
    uint32_t track_sid = SH_SCRIPT_SPAWN_ID_NONE;
    uint8_t *bytes = NULL;
    size_t len = 0;
    sh_audio_pcm pcm;
    int dec;
    uint32_t voice_id = 0;

    memset(&opts, 0, sizeof opts);
    opts.volume = 1.0f;
    opts.pitch = 1.0f;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);

        lua_getfield(L, 2, "volume");
        if (!lua_isnil(L, -1))
            opts.volume = (float)sh_script_api_check_number(L, -1, "audio.play_wav", "volume");
        lua_pop(L, 1);

        lua_getfield(L, 2, "pitch");
        if (!lua_isnil(L, -1))
            opts.pitch = (float)sh_script_api_check_number(L, -1, "audio.play_wav", "pitch");
        lua_pop(L, 1);

        lua_getfield(L, 2, "loop");
        if (!lua_isnil(L, -1))
            opts.loop = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);

        lua_getfield(L, 2, "min_dist");
        if (!lua_isnil(L, -1))
            opts.min_dist = (float)sh_script_api_check_number(L, -1, "audio.play_wav", "min_dist");
        lua_pop(L, 1);

        lua_getfield(L, 2, "max_dist");
        if (!lua_isnil(L, -1))
            opts.max_dist = (float)sh_script_api_check_number(L, -1, "audio.play_wav", "max_dist");
        lua_pop(L, 1);

        lua_getfield(L, 2, "position");
        if (!lua_isnil(L, -1)) {
            sh_script_api_check_vec(L, -1, "audio.play_wav", "position", opts.pos);
            opts.is_3d = 1;
            opts.has_pos = 1;
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "entity");
        if (!lua_isnil(L, -1)) {
            void *ent = sh_script_api_entity(L, -1, "audio.play_wav", NULL);
            if (!ent) {
                lua_pop(L, 1);
                lua_pushinteger(L, 0);
                return 1;
            }
            apply_entity_3d_opt(ent, &opts, &track_sid);
        }
        lua_pop(L, 1);
    }

    if (!g_ae || !g_ae->read_asset || !salt || !salt[0]) {
        lua_pushinteger(L, 0);
        return 1;
    }
    if (!g_ae->read_asset(salt, path, &bytes, &len) || !bytes || len == 0) {
        if (bytes) {
            if (g_ae->free_asset) g_ae->free_asset(bytes);
            else free(bytes);
        }
        lua_pushinteger(L, 0);
        return 1;
    }

    dec = sh_audio_decode(bytes, len, &pcm);
    if (g_ae->free_asset) g_ae->free_asset(bytes);
    else free(bytes);

    if (dec != SH_AUDIO_DECODE_OK) {
        lua_pushinteger(L, 0);
        return 1;
    }

    voice_id = sh_audio_mixer_play_pcm_take(pcm.samples, pcm.frame_count, pcm.sample_rate, pcm.channels, &opts);
    if (voice_id && track_sid != SH_SCRIPT_SPAWN_ID_NONE) track_ent_voice(voice_id, track_sid);
    lua_pushinteger(L, (lua_Integer)voice_id);
    return 1;
}

static int l_audio_play_speech(lua_State *L)
{
    const char *name = sh_script_api_check_text(L, 1, "audio.play_speech", "name", 200);
    const char *salt = sh_script_salt(L);
    sh_audio_play_opts opts;
    uint32_t track_sid = SH_SCRIPT_SPAWN_ID_NONE;
    uint8_t *bytes = NULL;
    size_t len = 0;
    int from_engine = 0;
    sh_audio_pcm pcm;
    int dec;
    uint32_t voice_id = 0;

    memset(&opts, 0, sizeof opts);
    opts.volume = 1.0f;
    opts.pitch = 1.0f;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "volume");
        if (!lua_isnil(L, -1)) opts.volume = (float)sh_script_api_check_number(L, -1, "audio.play_speech", "volume");
        lua_pop(L, 1);
        lua_getfield(L, 2, "pitch");
        if (!lua_isnil(L, -1)) opts.pitch = (float)sh_script_api_check_number(L, -1, "audio.play_speech", "pitch");
        lua_pop(L, 1);
        lua_getfield(L, 2, "loop");
        if (!lua_isnil(L, -1)) opts.loop = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);
        lua_getfield(L, 2, "min_dist");
        if (!lua_isnil(L, -1)) opts.min_dist = (float)sh_script_api_check_number(L, -1, "audio.play_speech", "min_dist");
        lua_pop(L, 1);
        lua_getfield(L, 2, "max_dist");
        if (!lua_isnil(L, -1)) opts.max_dist = (float)sh_script_api_check_number(L, -1, "audio.play_speech", "max_dist");
        lua_pop(L, 1);
        lua_getfield(L, 2, "position");
        if (!lua_isnil(L, -1)) {
            sh_script_api_check_vec(L, -1, "audio.play_speech", "position", opts.pos);
            opts.is_3d = 1;
            opts.has_pos = 1;
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "entity");
        if (!lua_isnil(L, -1)) {
            void *ent = sh_script_api_entity(L, -1, "audio.play_speech", NULL);
            if (!ent) {
                lua_pop(L, 1);
                lua_pushinteger(L, 0);
                return 1;
            }
            apply_entity_3d_opt(ent, &opts, &track_sid);
        }
        lua_pop(L, 1);
    }

    if (!salt || !salt[0]) {
        lua_pushinteger(L, 0);
        return 1;
    }

    if (!sh_sdk_speech_lookup(salt, name, &bytes, &len)) {
        char wav_name[240];
        size_t nlen = strlen(name);
        if (nlen > 4 && _stricmp(name + nlen - 4, ".wav") == 0)
            _snprintf_s(wav_name, sizeof wav_name, _TRUNCATE, "%s", name);
        else if (nlen > 5 && _stricmp(name + nlen - 5, ".decl") == 0)
            _snprintf_s(wav_name, sizeof wav_name, _TRUNCATE, "%.*s.wav", (int)(nlen - 5), name);
        else
            _snprintf_s(wav_name, sizeof wav_name, _TRUNCATE, "%s.wav", name);

        if (!g_ae || !g_ae->read_asset || !g_ae->read_asset(salt, wav_name, &bytes, &len) || !bytes || len == 0) {
            if (bytes) {
                if (g_ae && g_ae->free_asset) g_ae->free_asset(bytes);
                else free(bytes);
            }
            lua_pushinteger(L, 0);
            return 1;
        }
        from_engine = 1;
    }

    dec = sh_audio_decode(bytes, len, &pcm);
    if (from_engine && g_ae && g_ae->free_asset) g_ae->free_asset(bytes);
    else free(bytes);

    if (dec != SH_AUDIO_DECODE_OK) {
        lua_pushinteger(L, 0);
        return 1;
    }

    voice_id = sh_audio_mixer_play_pcm_take(pcm.samples, pcm.frame_count, pcm.sample_rate, pcm.channels, &opts);
    if (voice_id && track_sid != SH_SCRIPT_SPAWN_ID_NONE) track_ent_voice(voice_id, track_sid);
    lua_pushinteger(L, (lua_Integer)voice_id);
    return 1;
}

static int l_audio_speak(lua_State *L)
{
    size_t tlen = 0;
    const char *text = luaL_checklstring(L, 1, &tlen);
    const char *salt = sh_script_salt(L);
    sh_speech_spec spec;
    sh_audio_play_opts opts;
    uint32_t track_sid = SH_SCRIPT_SPAWN_ID_NONE;
    char key[65];
    char why[256];
    char cache_dir[MAX_PATH];
    const char *use_cache = NULL;
    uint8_t *bytes = NULL;
    size_t len = 0;
    int from_engine = 0;
    sh_audio_pcm pcm;
    int dec;
    uint32_t voice_id = 0;

    if (!text || tlen == 0) {
        lua_pushinteger(L, 0);
        return 1;
    }

    memset(&spec, 0, sizeof spec);
    if (tlen >= sizeof spec.text) tlen = sizeof spec.text - 1;
    memcpy(spec.text, text, tlen);
    spec.text[tlen] = 0;
    spec.rate = 0;
    spec.pitch = 0;
    spec.volume = 100;
    spec.sample_rate = 24000;

    memset(&opts, 0, sizeof opts);
    opts.volume = 1.0f;
    opts.pitch = 1.0f;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "voice");
        if (lua_type(L, -1) == LUA_TSTRING) {
            const char *v = lua_tostring(L, -1);
            if (v) _snprintf_s(spec.voice, sizeof spec.voice, _TRUNCATE, "%s", v);
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "rate");
        if (!lua_isnil(L, -1)) {
            int r = (int)sh_script_api_check_number(L, -1, "audio.speak", "rate");
            spec.rate = r < -10 ? -10 : (r > 10 ? 10 : r);
        } else {
            lua_pop(L, 1);
            lua_getfield(L, 2, "speed");
            if (!lua_isnil(L, -1)) {
                int r = (int)sh_script_api_check_number(L, -1, "audio.speak", "speed");
                spec.rate = r < -10 ? -10 : (r > 10 ? 10 : r);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "tone");
        if (!lua_isnil(L, -1)) {
            int p = (int)sh_script_api_check_number(L, -1, "audio.speak", "tone");
            spec.pitch = p < -10 ? -10 : (p > 10 ? 10 : p);
        } else {
            lua_pop(L, 1);
            lua_getfield(L, 2, "pitch");
            if (!lua_isnil(L, -1)) {
                int p = (int)sh_script_api_check_number(L, -1, "audio.speak", "pitch");
                spec.pitch = p < -10 ? -10 : (p > 10 ? 10 : p);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "volume");
        if (!lua_isnil(L, -1)) opts.volume = (float)sh_script_api_check_number(L, -1, "audio.speak", "volume");
        lua_pop(L, 1);
        lua_getfield(L, 2, "loop");
        if (!lua_isnil(L, -1)) opts.loop = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);
        lua_getfield(L, 2, "min_dist");
        if (!lua_isnil(L, -1)) opts.min_dist = (float)sh_script_api_check_number(L, -1, "audio.speak", "min_dist");
        lua_pop(L, 1);
        lua_getfield(L, 2, "max_dist");
        if (!lua_isnil(L, -1)) opts.max_dist = (float)sh_script_api_check_number(L, -1, "audio.speak", "max_dist");
        lua_pop(L, 1);
        lua_getfield(L, 2, "position");
        if (!lua_isnil(L, -1)) {
            sh_script_api_check_vec(L, -1, "audio.speak", "position", opts.pos);
            opts.is_3d = 1;
            opts.has_pos = 1;
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "entity");
        if (!lua_isnil(L, -1)) {
            void *ent = sh_script_api_entity(L, -1, "audio.speak", NULL);
            if (!ent) {
                lua_pop(L, 1);
                lua_pushinteger(L, 0);
                return 1;
            }
            apply_entity_3d_opt(ent, &opts, &track_sid);
        }
        lua_pop(L, 1);
    }

    sh_sdk_speech_cache_key(&spec, key);

    /* First check pre-baked speech WAVs carried by the mod or map slice. */
    if (salt && salt[0] && g_ae && g_ae->read_asset) {
        char baked_rel[96];
        _snprintf_s(baked_rel, sizeof baked_rel, _TRUNCATE, "speech/%s.wav", key);
        if (g_ae->read_asset(salt, baked_rel, &bytes, &len) && bytes && len > 0) {
            from_engine = 1;
        } else if (bytes) {
            if (g_ae->free_asset) g_ae->free_asset(bytes);
            else free(bytes);
            bytes = NULL;
            len = 0;
        }
    }

    if (!bytes) {
#ifndef SH_SCRIPT_PURE
        char local_app[MAX_PATH];
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", local_app, sizeof local_app);
        if (n > 0 && n < sizeof local_app - 32) {
            _snprintf_s(cache_dir, sizeof cache_dir, _TRUNCATE, "%s\\snapmap-plus\\cache\\speech", local_app);
            CreateDirectoryA(cache_dir, NULL);
            use_cache = cache_dir;
        }
#else
        (void)cache_dir;
#endif
        why[0] = 0;
        if (!sh_sdk_speech_bake(&spec, use_cache, &bytes, &len, NULL, why, sizeof why) || !bytes || len == 0) {
            free(bytes);
            lua_pushinteger(L, 0);
            return 1;
        }
    }

    dec = sh_audio_decode(bytes, len, &pcm);
    if (from_engine && g_ae && g_ae->free_asset) g_ae->free_asset(bytes);
    else free(bytes);

    if (dec != SH_AUDIO_DECODE_OK) {
        lua_pushinteger(L, 0);
        return 1;
    }

    voice_id = sh_audio_mixer_play_pcm_take(pcm.samples, pcm.frame_count, pcm.sample_rate, pcm.channels, &opts);
    if (voice_id && track_sid != SH_SCRIPT_SPAWN_ID_NONE) track_ent_voice(voice_id, track_sid);
    lua_pushinteger(L, (lua_Integer)voice_id);
    return 1;
}

static int l_audio_stop_voice(lua_State *L)
{
    uint32_t vid = (uint32_t)luaL_checkinteger(L, 1);
    int fade_ms = (int)luaL_optinteger(L, 2, 0);
    if (fade_ms < 0) fade_ms = 0;
    lua_pushboolean(L, sh_audio_mixer_stop_voice(vid, fade_ms));
    return 1;
}

static int l_audio_stop_all_voices(lua_State *L)
{
    int fade_ms = (int)luaL_optinteger(L, 1, 0);
    if (fade_ms < 0) fade_ms = 0;
    sh_audio_mixer_stop_all(fade_ms);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_audio_set_voice_volume(lua_State *L)
{
    uint32_t vid = (uint32_t)luaL_checkinteger(L, 1);
    float vol = (float)sh_script_api_check_number(L, 2, "audio.set_voice_volume", "volume");
    lua_pushboolean(L, sh_audio_mixer_set_volume(vid, vol));
    return 1;
}

static int l_audio_set_voice_pitch(lua_State *L)
{
    uint32_t vid = (uint32_t)luaL_checkinteger(L, 1);
    float pitch = (float)sh_script_api_check_number(L, 2, "audio.set_voice_pitch", "pitch");
    lua_pushboolean(L, sh_audio_mixer_set_pitch(vid, pitch));
    return 1;
}

static int l_audio_is_voice_playing(lua_State *L)
{
    uint32_t vid = (uint32_t)luaL_checkinteger(L, 1);
    lua_pushboolean(L, sh_audio_mixer_is_playing(vid));
    return 1;
}

#include "script_api_audio.gen.h"

void sh_script_audio_register(void)
{
    if (g_audio_registered) return;
    g_audio_registered = 1;
    sh_script_api_add_rows(k_api_audio, K_API_AUDIO_COUNT);
    sh_script_api_add_closer(sh_script_audio_reset);
    sh_script_api_add_ticker(sh_script_audio_tick);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef uint32_t (*ak_get_id_fn)(const char *name);
typedef uint32_t (*ak_post_event_fn)(uint32_t event_id, uint64_t game_obj, uint32_t flags,
                                     void *cb, void *cookie, uint32_t n_ext, void *ext, uint32_t playing_id);
typedef void     (*ak_stop_playing_fn)(uint32_t playing_id, int fade_ms, int curve);
typedef void     (*ak_stop_all_fn)(uint64_t game_obj);
typedef int      (*ak_set_rtpc_fn)(const char *name, float val, uint64_t game_obj, int fade_ms, int curve, unsigned char bypass);
typedef int      (*ak_set_state_fn)(uint32_t group_id, uint32_t state_id);
typedef int      (*ak_set_switch_fn)(const char *group, const char *state, uint64_t game_obj);
typedef int      (*ak_reg_obj_fn)(uint64_t game_obj, uint32_t flags);
typedef int      (*ak_unreg_obj_fn)(uint64_t game_obj);
typedef int      (*ak_set_pos_fn)(uint64_t game_obj, const float *ak_sound_pos);

/* CAkBankMgr virtual calls verified in AudioBankLoad (VK 0x141D28980 / GL 0x141D42F00) */
typedef int      (*ak_bank_prep_sync_fn)(void *mgr, void *sync_cookie);
typedef int      (*ak_bank_queue_cmd_fn)(void *mgr, const void *queue_item);
typedef int      (*ak_bank_wait_sync_fn)(void *mgr, void *sync_cookie, int queue_res);

typedef struct ak_bank_queue_item {
    uint32_t    eType;              /* +0x00: 0 = AkBankQueueItemType_Load */
    uint32_t    pad0;               /* +0x04 */
    void       *pfnBankCallback;    /* +0x08: *g_ak_default_bank_cb_slot */
    void       *pCookie;            /* +0x10: sync_cookie[24] */
    uint32_t    eLoadSource;        /* +0x18: 2 = AkBankLoadFlag_InMemory */
    uint32_t    pad1;               /* +0x1C */
    uint32_t    bankID;             /* +0x20: FNV-1 bank ID */
    int32_t     memPoolId;          /* +0x24: -1 (AK_DEFAULT_POOL_ID) */
    const void *pInMemoryBankPtr;   /* +0x28: process-pinned .bnk bytes */
    uint32_t    uInMemoryBankSize;  /* +0x30: byte length */
    uint32_t    pad2;               /* +0x34 */
} ak_bank_queue_item;

static ak_get_id_fn       g_ak_get_id;
static ak_post_event_fn   g_ak_post_event;
static ak_stop_playing_fn g_ak_stop_playing;
static ak_stop_all_fn     g_ak_stop_all;
static ak_set_rtpc_fn     g_ak_set_rtpc;
static ak_set_state_fn    g_ak_set_state;
static ak_set_switch_fn   g_ak_set_switch;
static ak_reg_obj_fn      g_ak_reg_obj;
static ak_unreg_obj_fn    g_ak_unreg_obj;
static ak_set_pos_fn      g_ak_set_pos;
static void             **g_ak_bank_mgr_slot;
static void             **g_ak_default_bank_cb_slot;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static uint32_t eng_id_from_string(const char *name)
{
    uint32_t r = 0;
    if (!g_ak_get_id || !name || !name[0]) return 0;
    __try { r = g_ak_get_id(name); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static uint32_t eng_post_event(uint32_t event_id, uint64_t game_obj)
{
    uint32_t r = 0;
    if (!g_ak_post_event || !event_id) return 0;
    __try { r = g_ak_post_event(event_id, game_obj, 0, NULL, NULL, 0, NULL, 0); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static int eng_stop_playing(uint32_t pid, int fade_ms)
{
    if (!g_ak_stop_playing || !pid) return 0;
    __try { g_ak_stop_playing(pid, fade_ms, 4 /* AkCurveInterpolation_Linear */); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int eng_stop_all(uint64_t game_obj)
{
    if (!g_ak_stop_all) return 0;
    __try { g_ak_stop_all(game_obj); return 1; }
    __except (av_only(GetExceptionCode())) { return 0; }
}

static int eng_set_rtpc(const char *name, float val, uint64_t game_obj, int fade_ms)
{
    int r = 0;
    if (!g_ak_set_rtpc || !name || !name[0]) return 0;
    __try { r = (g_ak_set_rtpc(name, val, game_obj, fade_ms, 4, 0) == 1); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static int eng_set_state(uint32_t gid, uint32_t sid)
{
    int r = 0;
    if (!g_ak_set_state || !gid || !sid) return 0;
    __try { r = (g_ak_set_state(gid, sid) == 1); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static int eng_set_switch(const char *grp, const char *st, uint64_t game_obj)
{
    int r = 0;
    if (!g_ak_set_switch || !grp || !st) return 0;
    __try { r = (g_ak_set_switch(grp, st, game_obj) == 1); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static int eng_register_obj(uint64_t game_obj, uint32_t flags)
{
    int r = 0;
    if (!g_ak_reg_obj) return 0;
    __try { r = (g_ak_reg_obj(game_obj, flags) == 1); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static int eng_unregister_obj(uint64_t game_obj)
{
    int r = 0;
    if (!g_ak_unreg_obj) return 0;
    __try { r = (g_ak_unreg_obj(game_obj) == 1); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static int eng_set_position(uint64_t game_obj, const float pos[3], const float fwd[3], const float up[3])
{
    /* AkSoundPosition in Wwise 2015: Position(3), OrientationFront(3), OrientationTop(3). */
    float sp[9];
    int r = 0;
    if (!g_ak_set_pos || !game_obj || !pos || !fwd || !up) return 0;
    sh_script_audio_to_wwise_pos(pos, fwd, up, sp);
    __try { r = (g_ak_set_pos(game_obj, sp) == 1); }
    __except (av_only(GetExceptionCode())) { r = 0; }
    return r;
}

static uint64_t eng_entity_game_obj(void *ent)
{
    uint64_t id = SH_AUDIO_GAMEOBJ_GLOBAL;
    if (!ent) return id;
    __try {
        int32_t ent_num = *(const int32_t *)((const uint8_t *)ent + 0x08u);
        id = sh_script_audio_entity_obj_id(ent_num);
    } __except (av_only(GetExceptionCode())) {
        id = SH_AUDIO_GAMEOBJ_GLOBAL;
    }
    return id;
}

static int eng_pcm_available(void)
{
    return g_pcm_cb_slots != NULL &&
           g_ak_bank_mgr_slot != NULL &&
           g_ak_default_bank_cb_slot != NULL &&
           g_ak_post_event != NULL;
}

static int eng_load_bank_mem(const void *data, uint32_t size, uint32_t bank_id)
{
    int ok = 0;
    if (!g_ak_bank_mgr_slot || !g_ak_default_bank_cb_slot || !data || size < 40 || !bank_id)
        return 0;
    __try {
        void *mgr = *g_ak_bank_mgr_slot;
        if (mgr) {
            void **vtbl = *(void ***)mgr;
            ak_bank_prep_sync_fn prep_sync = (ak_bank_prep_sync_fn)vtbl[0x20 / 8];
            ak_bank_queue_cmd_fn queue_cmd = (ak_bank_queue_cmd_fn)vtbl[0x18 / 8];
            ak_bank_wait_sync_fn wait_sync = (ak_bank_wait_sync_fn)vtbl[0x28 / 8];
            uint8_t sync_cookie[32];
            memset(sync_cookie, 0, sizeof sync_cookie);
            if (prep_sync(mgr, sync_cookie) == 1) {
                ak_bank_queue_item item;
                int qr, wr;
                memset(&item, 0, sizeof item);
                item.eType = 0; /* Load */
                item.pfnBankCallback = *g_ak_default_bank_cb_slot;
                item.pCookie = sync_cookie;
                item.eLoadSource = 2; /* AkBankLoadFlag_InMemory */
                item.bankID = bank_id;
                item.memPoolId = -1; /* AK_DEFAULT_POOL_ID */
                item.pInMemoryBankPtr = data;
                item.uInMemoryBankSize = size;
                qr = queue_cmd(mgr, &item);
                wr = wait_sync(mgr, sync_cookie, qr);
                /* 1 = AK_Success, 0x45 (69) = AK_BankAlreadyLoaded */
                ok = (wr == 1 || wr == 0x45) ? 1 : 0;
            }
        }
    } __except (av_only(GetExceptionCode())) {
        ok = 0;
    }
    return ok;
}

static int eng_read_asset(const char *salt, const char *rel_path, uint8_t **out_bytes, size_t *out_len)
{
    char norm[256];
    char req[320];
    char prefix[40];
    size_t i, nlen;
    unsigned char *bytes = NULL;
    size_t len = 0;

    if (!out_bytes || !out_len) return 0;
    *out_bytes = NULL;
    *out_len = 0;
    if (!salt || !salt[0] || !rel_path || !rel_path[0]) return 0;

    nlen = strlen(rel_path);
    if (nlen == 0 || nlen >= sizeof norm) return 0;
    for (i = 0; i < nlen; i++) {
        char c = rel_path[i];
        if (c == '\\') c = '/';
        if (c == ':') return 0;
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        norm[i] = c;
    }
    norm[nlen] = '\0';
    if (norm[0] == '/' || strstr(norm, "..") != NULL) return 0;

    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "mods/%s/", salt);
    _strlwr_s(prefix, sizeof prefix);

    if (strncmp(norm, "mods/", 5) == 0) {
        /* Refuse cross-mod path escape. */
        if (strncmp(norm, prefix, strlen(prefix)) != 0) return 0;
        if (sh_modserve_open(norm, &bytes, &len) == 1) {
            *out_bytes = (uint8_t *)bytes;
            *out_len = len;
            return 1;
        }
        return 0;
    }

    _snprintf_s(req, sizeof req, _TRUNCATE, "%s%s", prefix, norm);
    if (sh_modserve_open(req, &bytes, &len) == 1) {
        *out_bytes = (uint8_t *)bytes;
        *out_len = len;
        return 1;
    }
    if (strncmp(norm, "sound/", 6) != 0 && strncmp(norm, "audio/", 6) != 0) {
        _snprintf_s(req, sizeof req, _TRUNCATE, "%ssound/%s", prefix, norm);
        if (sh_modserve_open(req, &bytes, &len) == 1) {
            *out_bytes = (uint8_t *)bytes;
            *out_len = len;
            return 1;
        }
        _snprintf_s(req, sizeof req, _TRUNCATE, "%saudio/%s", prefix, norm);
        if (sh_modserve_open(req, &bytes, &len) == 1) {
            *out_bytes = (uint8_t *)bytes;
            *out_len = len;
            return 1;
        }
    }
    return 0;
}

static void eng_free_asset(uint8_t *bytes)
{
    if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
}

static uint32_t eng_own_event(const char *salt, uint32_t event_id)
{
    return sh_modserve_own_event(salt, event_id) ? sh_mb_sound_event(event_id, salt) : 0;
}

static const sh_script_audio_engine k_audio_engine = {
    eng_id_from_string,
    eng_post_event,
    eng_stop_playing,
    eng_stop_all,
    eng_set_rtpc,
    eng_set_state,
    eng_set_switch,
    eng_register_obj,
    eng_unregister_obj,
    eng_set_position,
    eng_entity_game_obj,
    eng_pcm_available,
    eng_load_bank_mem,
    eng_read_asset,
    eng_free_asset,
    eng_own_event
};

int sh_script_audio_install(const uint8_t *module_base)
{
    sig_result r;
    int ok = 0;
    if (!module_base) return 0;
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_GET_ID], &r) == SIG_OK) {
        g_ak_get_id = (ak_get_id_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_POST_EVENT], &r) == SIG_OK) {
        g_ak_post_event = (ak_post_event_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_STOP_PLAYING], &r) == SIG_OK) {
        g_ak_stop_playing = (ak_stop_playing_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_STOP_ALL], &r) == SIG_OK) {
        g_ak_stop_all = (ak_stop_all_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_SET_RTPC], &r) == SIG_OK) {
        g_ak_set_rtpc = (ak_set_rtpc_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_SET_STATE], &r) == SIG_OK) {
        g_ak_set_state = (ak_set_state_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_SET_SWITCH], &r) == SIG_OK) {
        g_ak_set_switch = (ak_set_switch_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_REGISTER_OBJ], &r) == SIG_OK) {
        g_ak_reg_obj = (ak_reg_obj_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_UNREGISTER_OBJ], &r) == SIG_OK) {
        g_ak_unreg_obj = (ak_unreg_obj_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_SET_POSITION], &r) == SIG_OK) {
        g_ak_set_pos = (ak_set_pos_fn)r.addr; ok++;
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_PCM_EXEC_CALLSITE], &r) == SIG_OK) {
        const uint8_t *site = (const uint8_t *)r.addr + 3; /* FF 15 <disp32> */
        if (site[0] == 0xFF && site[1] == 0x15) {
            int32_t disp = 0;
            memcpy(&disp, site + 2, 4);
            g_pcm_cb_slots = (void **)(site + 6 + disp);
            ok++;
        }
    }
    if (sig_resolve_one(module_base, &SH_AUDIO_SIGNATURES[SH_AUDIO_SIG_LOAD_BANK_SYNC], &r) == SIG_OK) {
        const uint8_t *fn = (const uint8_t *)r.addr;
        const uint8_t *mgr_site = fn + SH_AUDIO_LOADBANK_MGR_OFF;
        const uint8_t *cb_site  = fn + SH_AUDIO_LOADBANK_CB_OFF;
        if (mgr_site[0] == 0x48 && mgr_site[1] == 0x8B && mgr_site[2] == 0x0D &&
            cb_site[0]  == 0x48 && cb_site[1]  == 0x8B && cb_site[2]  == 0x05) {
            int32_t d_mgr = 0, d_cb = 0;
            memcpy(&d_mgr, mgr_site + 3, 4);
            memcpy(&d_cb,  cb_site  + 3, 4);
            g_ak_bank_mgr_slot = (void **)(mgr_site + 7 + d_mgr);
            g_ak_default_bank_cb_slot = (void **)(cb_site + 7 + d_cb);
            ok++;
        }
    }
    sh_script_audio_set_engine(&k_audio_engine);
    sh_script_audio_register();
    if (ok >= 10)
        backend_log("SCRIPTS: Wwise audio, AkAudioInput mixer & in-memory sysbank seam resolved");
    return ok >= 10;
}

#endif /* SH_SCRIPT_PURE */
