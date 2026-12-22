/* script_api_audio.c -- Wwise Audio, Music, AkAudioInput PCM software mixer & WAV playback.
 * Strictly map-isolated: every playing ID, software-mixed voice, and custom game object
 * registered by Lua is tracked and torn down on map_end (sh_script_audio_reset).
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <stdio.h>
#include <float.h>
#include "../render/script_api_combat.h"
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
#include "../../script_api_reflect.h"
#include "../net/script_api_net.h"
#include "../../../modserve.h"
#include "../../../modbundle.h"   /* sh_mb_sound_event: a mod's own event as its served bank holds it */
#endif

/* The game thread owns all lists. An end token lives at a stable address
 * until Wwise has delivered the event or CancelEventCallback has drained it. */
typedef struct audio_callback {
    lua_State *state;
    int ref;
    const char *salt;
} audio_callback;

typedef struct audio_event {
    audio_callback cb;
    volatile LONG ended;
    uint64_t object;
    uint32_t event;
    int stopped;
} audio_event;

typedef struct audio_object {
    uint64_t id;
    const char *salt;
} audio_object;

typedef struct mix_baseline {
    struct mix_baseline *next;
    uint32_t key, state;
    float value;
    int is_state;
    char name[];
} mix_baseline;

typedef struct voice_owner {
    uint32_t id, spawn;
    const char *salt;
} voice_owner;

static const sh_script_audio_engine *g_ae;
static int g_audio_registered, g_restore_failures;
static mix_baseline *g_baselines;
static voice_owner g_voices[SH_AUDIO_MIXER_MAX_VOICES];
static int g_nent_voices;
static audio_object *g_tracked_objs;
static int g_ntracked_objs, g_obj_cap;
/* The diagnostic reader reads the contiguous playing ids by symbol. */
static uint32_t g_tracked_playing[256];
static audio_event *g_events[256];
static int g_ntracked_playing;

static int result(lua_State *L, int ok)
{
    lua_pushboolean(L, ok);
    return 1;
}

static int started(lua_State *L, uint32_t id)
{
    lua_pushboolean(L, id != 0);
    lua_pushinteger(L, id);
    return 2;
}

static float number(lua_State *L, int idx, const char *what)
{
    double x = sh_script_api_check_number(L, idx, "audio", what);
    if (!(x <= FLT_MAX && x >= -FLT_MAX)) luaL_error(L, "%s is outside the audio range", what);
    return (float)x;
}

static float unit(lua_State *L, int idx, const char *what)
{
    float x = number(L, idx, what);
    if (x < 0 || x > 1) luaL_error(L, "%s must be between 0 and 1", what);
    return x;
}

static int duration_ms(lua_State *L, int idx)
{
    lua_Integer t = luaL_optinteger(L, idx, 0);
    if (t < 0 || t > INT_MAX) luaL_error(L, "Enter a nonnegative fade in milliseconds");
    return (int)t;
}

static float option(lua_State *L, int table, const char *key, float fallback)
{
    if (lua_isnoneornil(L, table)) return fallback;
    luaL_checktype(L, table, LUA_TTABLE);
    lua_getfield(L, table, key);
    if (!lua_isnil(L, -1)) fallback = number(L, -1, key);
    lua_pop(L, 1);
    return fallback;
}

static int flag(lua_State *L, int table, const char *key, int fallback)
{
    if (lua_isnoneornil(L, table)) return fallback;
    luaL_checktype(L, table, LUA_TTABLE);
    lua_getfield(L, table, key);
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TBOOLEAN);
        fallback = lua_toboolean(L, -1);
    }
    lua_pop(L, 1);
    return fallback;
}

static int fade_curve(lua_State *L, int idx)
{
    float n = option(L, idx, "curve", 4);
    if (n < 0 || n > 8 || (int)n != n) luaL_error(L, "Use a Wwise fade curve from 0 to 8");
    return (int)n;
}

static void field_number(lua_State *L, const char *key, double n)
{
    lua_pushnumber(L, n);
    lua_setfield(L, -2, key);
}

static uint32_t audio_id(lua_State *L, int idx)
{
    if (lua_type(L, idx) == LUA_TNUMBER) {
        lua_Integer id = luaL_checkinteger(L, idx);
        if (id < 0 || id > UINT32_MAX) luaL_error(L, "Use an unsigned 32-bit audio id");
        return (uint32_t)id;
    }
    return g_ae && g_ae->id_from_string ? g_ae->id_from_string(luaL_checkstring(L, idx)) : 0;
}

static int owned(const char *salt, const char *who)
{
    return !who || (salt && !strcmp(salt, who));
}

static void callback_ref(lua_State *L, int idx, audio_callback *cb)
{
    cb->salt = sh_script_salt(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    cb->state = lua_tothread(L, -1);
    lua_pop(L, 1);
    lua_pushvalue(L, idx);
    cb->ref = luaL_ref(L, LUA_REGISTRYINDEX);
}

typedef struct delivery {
    int ref, event;
    double value;
} delivery;

static int deliver_job(lua_State *L)
{
    delivery *d = lua_touserdata(L, 1);
    lua_rawgeti(L, LUA_REGISTRYINDEX, d->ref);
    luaL_unref(L, LUA_REGISTRYINDEX, d->ref);
    if (d->event) lua_pushinteger(L, (uint32_t)d->value);
    else lua_pushnumber(L, d->value);
    lua_call(L, 1, 0);
    return 0;
}

static void deliver(audio_callback cb, int event, double value)
{
    delivery d = { cb.ref, event, value };
    if (cb.state) (void)sh_script_call_on_state(cb.state, deliver_job, &d);
}

static void remove_event(int i)
{
    int last = --g_ntracked_playing;
    free(g_events[i]);
    g_events[i] = g_events[last];
    g_tracked_playing[i] = g_tracked_playing[last];
}

static int object_index(uint64_t id)
{
    int i;
    for (i = 0; i < g_ntracked_objs; i++) if (g_tracked_objs[i].id == id) return i;
    return -1;
}

static int register_object(uint64_t id, uint32_t flags, const char *salt)
{
    if (!g_ae || !g_ae->register_obj || object_index(id) >= 0) return 0;
    if (g_ntracked_objs >= g_obj_cap) {
        int cap = g_obj_cap ? g_obj_cap * 2 : 16;
        audio_object *ptr = realloc(g_tracked_objs, (size_t)cap * sizeof *ptr);
        if (!ptr) return 0;
        g_tracked_objs = ptr;
        g_obj_cap = cap;
    }
    if (!g_ae->register_obj(id, flags)) return 0;
    g_tracked_objs[g_ntracked_objs].id = id;
    g_tracked_objs[g_ntracked_objs++].salt = salt;
    return 1;
}

static int drop_object(int i)
{
    if (!g_ae || !g_ae->unregister_obj || !g_ae->unregister_obj(g_tracked_objs[i].id)) return 0;
    g_tracked_objs[i] = g_tracked_objs[--g_ntracked_objs];
    return 1;
}

static uint64_t custom_object(lua_State *L, int idx)
{
    uint64_t id = lua_isinteger(L, idx) ? (uint64_t)lua_tointeger(L, idx) : 0;
    int i = object_index(id);
    if (i < 0 || !owned(g_tracked_objs[i].salt, sh_script_salt(L)))
        sh_script_refuse(L, "Use a source from this mod's audio.register_obj because the game updates entity emitters every frame.");
    return id;
}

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
    if (id == SH_AUDIO_GAMEOBJ_ENT0 && object_index(id) < 0 && g_ae->register_obj) {
        if (!register_object(id, 1, NULL)) return 0;
    }
    return id;
}

static uint64_t opt_game_obj(lua_State *L, int idx, const char *call)
{
    int t = lua_type(L, idx);
    if (t == LUA_TNONE || t == LUA_TNIL) return SH_AUDIO_GAMEOBJ_GLOBAL;
    if (t == LUA_TNUMBER) return custom_object(L, idx);
    {
        void *e = sh_script_api_entity(L, idx, call, NULL);
        return e ? resolve_entity_obj(e) : 0;
    }
}

static int l_audio_id(lua_State *L)
{
    const char *s = luaL_checkstring(L, 1);
    uint32_t id = (g_ae && g_ae->id_from_string && s) ? g_ae->id_from_string(s) : 0;
    lua_pushinteger(L, (lua_Integer)id);
    return 1;
}

static uint32_t event_id(lua_State *L, int idx)
{
    uint32_t id, own;
    if (lua_isuserdata(L, idx)) {
        const char *name = luaL_tolstring(L, idx, NULL);
        id = g_ae && g_ae->id_from_string ? g_ae->id_from_string(name) : 0;
        lua_pop(L, 1);
        return id;
    }
    id = audio_id(L, idx);
    if (lua_type(L, idx) == LUA_TSTRING && id && g_ae->own_event &&
        (own = g_ae->own_event(sh_script_salt(L), id)) != 0) id = own;
    return id;
}

static int l_audio_post_event(lua_State *L)
{
    uint32_t ev = event_id(L, 1), pid = 0;
    uint64_t obj = opt_game_obj(L, 2, "audio.post_event");
    audio_callback cb = {0};
    audio_event *e;
    if (!ev || !obj || !g_ae || g_ntracked_playing >= (int)_countof(g_events)) return started(L, 0);
    cb.salt = sh_script_salt(L);
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        if (lua_getfield(L, 3, "on_end") != LUA_TNIL) {
            luaL_checktype(L, -1, LUA_TFUNCTION);
            if (!g_ae->post_end || !g_ae->cancel_end) return started(L, 0);
            callback_ref(L, lua_gettop(L), &cb);
        }
        lua_pop(L, 1);
    }
    e = calloc(1, sizeof *e);
    if (e) {
        e->cb = cb;
        e->object = obj;
        e->event = ev;
        if (g_ae->post_end && g_ae->cancel_end) pid = g_ae->post_end(ev, obj, &e->ended);
        else if (g_ae->post_event) pid = g_ae->post_event(ev, obj);
    }
    if (!pid) {
        free(e);
        if (cb.state) luaL_unref(L, LUA_REGISTRYINDEX, cb.ref);
    } else {
        g_events[g_ntracked_playing] = e;
        g_tracked_playing[g_ntracked_playing++] = pid;
    }
    return started(L, pid);
}

static int stop_event(int i, int ms, int curve)
{
    uint32_t pid = g_tracked_playing[i];
    audio_event *e = g_events[i];
    int ok;
    if (!g_ae || e->stopped || InterlockedCompareExchange(&e->ended, 0, 0)) return 0;
    ok = g_ae->stop_fade ? g_ae->stop_fade(pid, ms, curve) :
         (g_ae->stop_playing && g_ae->stop_playing(pid, ms));
    if (ok) {
        e->stopped = 1;
        if (!g_ae->post_end) remove_event(i);
    }
    return ok;
}

static int l_audio_stop_playing(lua_State *L)
{
    uint32_t id = audio_id(L, 1);
    int i, ms = duration_ms(L, 2), curve = fade_curve(L, 3);
    for (i = 0; i < g_ntracked_playing; i++)
        if (g_tracked_playing[i] == id && owned(g_events[i]->cb.salt, sh_script_salt(L)))
            return result(L, stop_event(i, ms, curve));
    return result(L, 0);
}

static int l_audio_stop_all(lua_State *L)
{
    uint64_t obj = opt_game_obj(L, 1, "audio.stop_all");
    int i, ok = 1;
    for (i = g_ntracked_playing - 1; i >= 0; i--) {
        audio_event *e = g_events[i];
        if (owned(e->cb.salt, sh_script_salt(L)) && (obj == SH_AUDIO_GAMEOBJ_GLOBAL || e->object == obj)
            && !e->stopped && !InterlockedCompareExchange(&e->ended, 0, 0))
            ok &= stop_event(i, 0, 4);
    }
    return result(L, ok);
}

static int l_audio_event_action(lua_State *L)
{
    static const char *const names[] = { "stop", "pause", "resume", "break", NULL };
    uint32_t ev = event_id(L, 1);
    int action = luaL_checkoption(L, 2, NULL, names);
    uint64_t obj = opt_game_obj(L, 3, "audio.event_action");
    int i, ok = 0, ms = duration_ms(L, 4), curve = fade_curve(L, 5);
    if (!g_ae || !g_ae->action) return result(L, 0);
    for (i = 0; i < g_ntracked_playing; i++) {
        audio_event *e = g_events[i];
        if (e->event == ev && owned(e->cb.salt, sh_script_salt(L)) &&
            (obj == SH_AUDIO_GAMEOBJ_GLOBAL || obj == e->object) && !e->stopped &&
            !InterlockedCompareExchange(&e->ended, 0, 0))
            ok |= g_ae->action(ev, action, e->object, ms, curve, g_tracked_playing[i]);
    }
    return result(L, ok);
}

/* Wwise queues writes. A second mod in the same frame must reuse the
 * first snapshot even when the first write has not reached Wwise yet. */
static mix_baseline *baseline(uint32_t key, int state)
{
    mix_baseline *b;
    for (b = g_baselines; b; b = b->next)
        if (b->key == key && b->is_state == state) return b;
    return NULL;
}

static mix_baseline *snapshot(const char *name, uint32_t key, int state)
{
    mix_baseline *b = calloc(1, sizeof *b + strlen(name) + 1);
    if (!b) return NULL;
    b->key = key;
    b->is_state = state;
    memcpy(b->name, name, strlen(name) + 1);
    if (state ? (g_ae->state && g_ae->state(name, &b->state)) :
                (g_ae->rtpc && g_ae->rtpc(name, SH_AUDIO_GAMEOBJ_GLOBAL, &b->value))) return b;
    free(b);
    return NULL;
}

static int commit_baseline(lua_State *L, mix_baseline *b, int ok)
{
    if (b && ok) {
        b->next = g_baselines;
        g_baselines = b;
    } else free(b);
    return result(L, ok);
}

static int l_audio_rtpc(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    uint64_t obj = opt_game_obj(L, 2, "audio.rtpc");
    float v;
    if (obj && g_ae && g_ae->rtpc && g_ae->rtpc(name, obj, &v)) lua_pushnumber(L, v);
    else lua_pushnil(L);
    return 1;
}

static int l_audio_set_rtpc(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    float val = number(L, 2, "value");
    uint64_t obj = opt_game_obj(L, 3, "audio.set_rtpc");
    int ms = duration_ms(L, 4), curve = fade_curve(L, 5), bypass = flag(L, 5, "bypass", 0);
    uint32_t key = audio_id(L, 1);
    mix_baseline *b = NULL;
    if (!key || !obj || !g_ae || !g_ae->set_rtpc) return result(L, 0);
    if (obj == SH_AUDIO_GAMEOBJ_GLOBAL && !baseline(key, 0) && !(b = snapshot(name, key, 0)))
        return result(L, 0);
    return commit_baseline(L, b, g_ae->rtpc_fade ? g_ae->rtpc_fade(name, val, obj, ms, curve, bypass)
                                                : g_ae->set_rtpc(name, val, obj, ms));
}

/* The linked GetState takes the group name. Resolve numeric groups
 * through the sound system's registered group names before querying. */
static const char *group_name(lua_State *L, uint32_t key)
{
    const unsigned char *sys;
    int i, count;
    if (lua_type(L, 1) == LUA_TSTRING) return lua_tostring(L, 1);
    if (!g_ae || !g_ae->system || !g_ae->id_from_string || !(sys = g_ae->system())) return NULL;
    count = *(const int *)(sys + 0xd87c0);
    for (i = 0; i < count; i++) {
        const char *s = *(const char **)(*(const unsigned char **)(sys + 0xd87b8) + (size_t)i * 0x220);
        if (s && g_ae->id_from_string(s) == key) return s;
    }
    return NULL;
}

static int l_audio_state(lua_State *L)
{
    const char *name = group_name(L, audio_id(L, 1));
    uint32_t state;
    if (name && g_ae && g_ae->state && g_ae->state(name, &state)) lua_pushinteger(L, state);
    else lua_pushnil(L);
    return 1;
}

static int l_audio_set_state(lua_State *L)
{
    uint32_t gid = audio_id(L, 1), sid = audio_id(L, 2);
    mix_baseline *b = NULL;
    if (!gid || !g_ae || !g_ae->set_state) return result(L, 0);
    if (!baseline(gid, 1)) {
        const char *name = group_name(L, gid);
        if (!name || !(b = snapshot(name, gid, 1))) return result(L, 0);
    }
    return commit_baseline(L, b, g_ae->set_state(gid, sid));
}

static int l_audio_set_aux_sends(lua_State *L)
{
    uint64_t id = custom_object(L, 1);
    sh_audio_send sends[4];
    size_t i, n;
    luaL_checktype(L, 2, LUA_TTABLE);
    n = lua_rawlen(L, 2);
    if (n > 4) return sh_script_refuse(L, "Wwise accepts up to four auxiliary sends.");
    for (i = 0; i < n; i++) {
        lua_rawgeti(L, 2, (lua_Integer)i + 1);
        luaL_checktype(L, -1, LUA_TTABLE);
        lua_getfield(L, -1, "bus");
        sends[i].bus = audio_id(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "level");
        sends[i].level = unit(L, -1, "send level");
        lua_pop(L, 2);
    }
    return result(L, g_ae && g_ae->aux && g_ae->aux(id, sends, (uint32_t)n));
}

static int l_audio_set_dry_level(lua_State *L)
{
    uint64_t id = custom_object(L, 1);
    float v = unit(L, 2, "dry level");
    return result(L, g_ae && g_ae->dry && g_ae->dry(id, v));
}

static int l_audio_set_occlusion(lua_State *L)
{
    uint64_t id = custom_object(L, 1);
    float a = unit(L, 2, "obstruction"), b = unit(L, 3, "occlusion");
    lua_Integer listener = luaL_optinteger(L, 4, 0);
    if (listener < 0 || listener >= 8) return sh_script_refuse(L, "Use a Wwise listener index from 0 to 7.");
    return result(L, g_ae && g_ae->occlusion && g_ae->occlusion(id, (uint32_t)listener, a, b));
}

static int l_audio_set_attenuation_scale(lua_State *L)
{
    uint64_t id = custom_object(L, 1);
    float v = number(L, 2, "attenuation scale");
    if (v <= 0) return sh_script_refuse(L, "Use a positive attenuation scale.");
    return result(L, g_ae && g_ae->scale && g_ae->scale(id, v));
}

static int l_audio_set_switch(lua_State *L)
{
    const char *grp = luaL_checkstring(L, 1);
    const char *st  = luaL_checkstring(L, 2);
    uint64_t obj = opt_game_obj(L, 3, "audio.set_switch");
    int ok = (obj && g_ae && g_ae->set_switch) ? g_ae->set_switch(grp, st, obj) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_audio_register_obj(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    uint32_t flags = (uint32_t)luaL_optinteger(L, 2, 0);
    if (id <= 0x3fff || id == SH_AUDIO_GAMEOBJ_ENT0 || id == SH_AUDIO_MIXER_2D_OBJ ||
        (id >= SH_AUDIO_MIXER_TEMP_OBJ_BASE && id < SH_AUDIO_MIXER_TEMP_OBJ_BASE + SH_AUDIO_MIXER_MAX_VOICES))
        return sh_script_refuse(L, "Choose a positive source id outside the entity and mixer ranges.");
    return result(L, register_object(id, flags, sh_script_salt(L)));
}

static int l_audio_unregister_obj(lua_State *L)
{
    return result(L, drop_object(object_index(custom_object(L, 1))));
}

static int l_audio_set_position(lua_State *L)
{
    uint64_t obj = custom_object(L, 1);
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

static void *shader_arg(lua_State *L, int idx, const char *call)
{
    const char *name;
    if (luaL_testudata(L, idx, "decl")) {
        lua_getfield(L, idx, "type");
        lua_pushvalue(L, idx);
        lua_call(L, 1, 1);
        if (strcmp(luaL_checkstring(L, -1), "sound"))
            sh_script_refuse(L, "%s needs a sound declaration.", call);
        lua_pop(L, 1);
        lua_getfield(L, idx, "name");
        lua_pushvalue(L, idx);
        lua_call(L, 1, 1);
        name = lua_tostring(L, -1);
    } else name = sh_script_check_sound_name(L, idx, call, 1, NULL);
    return name ? sh_script_decl_find("sound", name) : NULL;
}

static int sound_channel(lua_State *L, int idx)
{
    int channel;
    if (lua_isnoneornil(L, idx)) return 0;
    if (lua_isinteger(L, idx)) {
        lua_Integer n = lua_tointeger(L, idx);
        if (n >= 0 && n < 40) return (int)n;
    } else {
        const char *s = luaL_checkstring(L, idx);
        channel = sh_script_combat_channel(s);
        if (channel >= 0) return channel;
#ifndef SH_SCRIPT_PURE
        {
            long long value;
            if (sh_script_enum_value("soundChannel_t", s, &value) && value >= 0 && value < 40)
                return (int)value;
        }
#endif
    }
    return sh_script_refuse(L, "Use a sound channel such as voice, body or item, or its number from 0 to 39.");
}

static int l_play_sound(lua_State *L)
{
    void *e = sh_script_api_entity(L, 1, "play_sound", NULL);
    sh_script_earg a[2] = {0};
    if (!e) return result(L, 0);
    a[0].type = 'd';
    a[0].p = shader_arg(L, 2, "play_sound");
    a[1] = sh_script_earg_int(sound_channel(L, 3));
    return result(L, a[0].p && sh_script_api_event(e, "startSoundShader", a, 2, NULL));
}

static int l_speaker_set_sound(lua_State *L)
{
    void *e = sh_script_api_entity(L, 1, "set_sound", NULL);
    sh_script_earg a = {0};
    if (!e) return result(L, 0);
    a.type = 'd';
    a.p = shader_arg(L, 2, "set_sound");
    return result(L, a.p && sh_script_api_event(e, "setSoundShader", &a, 1, NULL));
}

static int l_speaker_sound(lua_State *L)
{
    const unsigned char *e = sh_script_api_entity(L, 1, "sound", NULL);
    /* idSpeaker.soundShader is a reflected idSoundShader pointer. */
    const void *shader = e ? *(void *const *)(e + 3208) : NULL;
    lua_pushstring(L, shader && g_ae && g_ae->shader_name ? g_ae->shader_name(shader) : NULL);
    return 1;
}

static int l_speaker_is_playing(lua_State *L)
{
    void *e = sh_script_api_entity(L, 1, "is_playing", NULL);
    sh_script_earg r;
    return result(L, e && sh_script_api_event(e, "isPlayingSound", NULL, 0, &r) && r.i);
}

static int l_audio_play_ai_sound(lua_State *L)
{
    const sh_script_engine *se = sh_script_api_engine();
    void *ai = sh_script_api_entity(L, 2, "audio.play_ai_sound", NULL);
    const unsigned char *shader;
    unsigned channel;
    if (!ai || !se || !se->spawn_id || !se->is_class || !se->is_class(ai, "idAI2")) return result(L, 0);
    shader = shader_arg(L, 3, "audio.play_ai_sound");
    channel = sound_channel(L, 4);
    if (!shader || sh_script_api_spawn_refusal(shader)) return result(L, 0);
    return result(L, g_ae && g_ae->send_ai &&
                  g_ae->send_ai(L, se->spawn_id(ai), *(const uint32_t *)(shader + 0x20), channel));
}

int sh_audio_push_sound(lua_State *L, void *ctx)
{
    site_audio_entity_sound *f = ctx;
    sh_script_api_push_engine_entity(L, f->p0);
    lua_pushstring(L, f->p3 && g_ae && g_ae->shader_name ? g_ae->shader_name(f->p3) : NULL);
    lua_pushinteger(L, f->p2);
    return 3;
}

int sh_audio_filter_sound(lua_State *L, int first, int count, void *ctx)
{
    site_audio_entity_sound *f = ctx;
    if (!count || lua_isnil(L, first)) return 0;
    if (lua_isboolean(L, first)) {
        if (lua_toboolean(L, first)) return 0;
        /* MS x64 returns the hidden address even for the zero sound handle. */
        if (f->p1) *(uint64_t *)f->p1 = 0;
        f->ret = f->p1;
        f->skip = 1;
        return 1;
    }
    {
        void *shader = shader_arg(L, first, "before_entity_sound");
        if (shader) f->p3 = shader;
    }
    return 0;
}

/* idSoundWorldLocal, build 13954591 on both renderers. Reacquire the
 * playing world on every entry because s_restart can replace it. */
typedef unsigned char *sound_world;
#define SLOT(w, index, fn) ((fn)(*(void ***)(w))[index])
#define AT(type, base, off) (*(type *)((unsigned char *)(base) + (off)))
typedef sound_world (*world_fn)(void *);
typedef struct random_value { float min, max, granularity; } random_value;
typedef struct sound_parms {
    float min_dist, max_dist;
    random_value volume, pitch, delay;
    float fade_in, fade_out;
    unsigned flags;
    unsigned char no_virtualize, padding[3];
} sound_parms;
typedef uint64_t *(*start_fn)(sound_world, uint64_t *, const char *, const void *, const float *,
                             const float *, int, const int *, const sound_parms *);
typedef unsigned char (*move_fn)(sound_world, uint64_t, const float *, const float *, int);
typedef unsigned char (*fade_fn)(sound_world, uint64_t, float, float);
typedef unsigned char (*valid_fn)(sound_world, uint64_t);
typedef void (*stop_fn)(sound_world, uint64_t);
typedef float (*level_fn)(sound_world, uint64_t);
typedef unsigned char (*audible_fn)(sound_world, void *, const uint64_t *);
typedef int (*clock_fn)(sound_world);
typedef struct sound_instance {
    struct sound_instance *next;
    sound_world world;
    const char *salt;
    uint64_t handle, key;
    float axis[9];
    int listener, fading;
    unsigned stop_at;
} sound_instance;
static sound_instance *g_sounds;
static uint64_t g_next_sound;

static sound_world world(void)
{
    void *s = g_ae && g_ae->system ? g_ae->system() : NULL;
    return s && SLOT(s, 7, world_fn) ? SLOT(s, 7, world_fn)(s) : NULL;
}

static void *listener(sound_world w, int requested)
{
    int i, count = AT(int, w, 0x1f60);
    for (i = 0; i < count; i++) {
        unsigned char *l = w + 0x140 + i * 0xf10;
        if (*l && (requested == -1 || AT(int, l, 0x40) == requested)) return l;
    }
    return NULL;
}

static int sound_valid(sound_instance *s, sound_world w)
{
    return w && s->world == w && SLOT(w, 14, valid_fn)(w, s->handle);
}

static void *sound_object(int kind, uint64_t key, const char **cls)
{
    sound_instance *s;
    (void)kind;
    (void)cls;
    for (s = g_sounds; s; s = s->next)
        if (s->key == key) return sound_valid(s, world()) ? s : NULL;
    return NULL;
}

static sound_instance *sound_arg(lua_State *L, const char *call)
{
    sound_instance *s = sh_script_check_handle(L, 1, SH_API_KIND_SOUND, call, NULL);
    return s && owned(s->salt, sh_script_salt(L)) ? s : NULL;
}

static void range_opt(lua_State *L, const char *field, random_value *r)
{
    if (lua_getfield(L, 3, field) == LUA_TTABLE) {
        int idx = lua_gettop(L);
        r->min = option(L, idx, "min", r->min);
        r->max = option(L, idx, "max", r->max);
        r->granularity = option(L, idx, "granularity", r->granularity);
        if (r->max < r->min || r->granularity < 0) luaL_error(L, "Invalid range for %s", field);
    } else if (!lua_isnil(L, -1)) {
        r->min = r->max = number(L, -1, field);
        r->granularity = 0;
    }
    lua_pop(L, 1);
}

static int l_audio_play_at(lua_State *L)
{
    const unsigned char *shader = shader_arg(L, 1, "audio.play_at");
    float pos[3], axis[9] = {1,0,0, 0,1,0, 0,0,1};
    int emitter = 0x3fff, listener_id = -1;
    sound_world w = world();
    sound_instance *s;
    sound_parms parms;
    sh_script_api_check_vec(L, 2, "audio.play_at", "position", pos);
    if (!shader || !w) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    memcpy(&parms, shader + 112, sizeof parms);
    if (!lua_isnoneornil(L, 3)) {
        int i;
        static const char *const flags[] = {"global","environmental","no_occlusion","looping","amplitude","ignore_dry"};
        luaL_checktype(L, 3, LUA_TTABLE);
        parms.min_dist = option(L, 3, "min_distance", parms.min_dist);
        parms.max_dist = option(L, 3, "max_distance", parms.max_dist);
        parms.fade_in = option(L, 3, "fade_in", parms.fade_in);
        parms.fade_out = option(L, 3, "fade_out", parms.fade_out);
        range_opt(L, "volume", &parms.volume);
        range_opt(L, "pitch", &parms.pitch);
        range_opt(L, "delay", &parms.delay);
        for (i = 0; i < 6; i++) {
            unsigned mask = 1u << i;
            if (flag(L, 3, flags[i], (parms.flags & mask) != 0)) parms.flags |= mask;
            else parms.flags &= ~mask;
        }
        parms.no_virtualize = (unsigned char)flag(L, 3, "no_virtualize", parms.no_virtualize);
        if (lua_getfield(L, 3, "axis") != LUA_TNIL) {
            luaL_checktype(L, -1, LUA_TTABLE);
            for (i = 0; i < 3; i++) {
                lua_rawgeti(L, -1, i + 1);
                sh_script_api_check_vec(L, -1, "audio.play_at", "axis", axis + i * 3);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "listener");
        listener_id = (int)luaL_optinteger(L, -1, -1);
        lua_pop(L, 1);
    }
    s = calloc(1, sizeof *s);
    if (!s) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    s->world = w;
    s->salt = sh_script_salt(L);
    s->listener = listener_id;
    memcpy(s->axis, axis, sizeof axis);
    SLOT(w, 7, start_fn)(w, &s->handle, s->salt, shader, pos, axis, listener_id, &emitter, &parms);
    if (!s->handle || !sound_valid(s, w)) {
        free(s);
        return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    }
    s->key = ++g_next_sound;
    s->next = g_sounds;
    g_sounds = s;
    sh_script_push_handle(L, SH_API_KIND_SOUND, s->key);
    return 1;
}

static int l_sound_stop(lua_State *L)
{
    sound_instance *s = sound_arg(L, "stop");
    int ms = duration_ms(L, 2);
    if (!s) return result(L, 0);
    if (ms) {
        if (!SLOT(s->world, 12, fade_fn)(s->world, s->handle, -60.0f, ms / 1000.f)) return result(L, 0);
        s->stop_at = (unsigned)SLOT(s->world, 52, clock_fn)(s->world) + (unsigned)ms;
        s->fading = 1;
    } else SLOT(s->world, 18, stop_fn)(s->world, s->handle);
    return result(L, 1);
}

static int sound_fade(lua_State *L, int slot, const char *call)
{
    sound_instance *s = sound_arg(L, call);
    return result(L, s && SLOT(s->world, slot, fade_fn)(s->world, s->handle, number(L, 2, call),
                                                        duration_ms(L, 3) / 1000.f));
}

static int l_sound_set_volume(lua_State *L)
{
    return sound_fade(L, 12, "set_volume");
}

static int l_sound_set_pitch(lua_State *L)
{
    return sound_fade(L, 13, "set_pitch");
}

static int l_sound_set_position(lua_State *L)
{
    sound_instance *s = sound_arg(L, "set_position");
    float p[3];
    if (!s) return result(L, 0);
    sh_script_api_check_vec(L, 2, "set_position", "position", p);
    return result(L, SLOT(s->world, 11, move_fn)(s->world, s->handle, p, s->axis, s->listener));
}

/* Slot 14 checked the generation in +0x58. Recheck the index before
 * reading the emitter's position or one of its two linear fades. */
static unsigned char *emitter_of(sound_instance *s)
{
    unsigned index;
    unsigned char **items, *e;
    if (!s) return NULL;
    index = (unsigned)(s->handle >> 32);
    items = AT(unsigned char **, s->world, 0x1f70);
    if (!items || index >= AT(unsigned, s->world, 0x1f78)) return NULL;
    e = items[index];
    return e && AT(uint64_t, e, 0x58) == s->handle ? e : NULL;
}

static int l_sound_position(lua_State *L)
{
    unsigned char *e = emitter_of(sound_arg(L, "position"));
    if (e) sh_script_api_push_vec(L, (const float *)(e + 0x2018));
    else lua_pushnil(L);
    return 1;
}

static int fade_value(lua_State *L, const char *call, int offset)
{
    sound_instance *s = sound_arg(L, call);
    unsigned char *e = emitter_of(s);
    if (!e) lua_pushnil(L);
    else {
        const unsigned char *fade = e + offset;
        int start = AT(int, fade, 0), end = AT(int, fade, 4);
        int now = SLOT(s->world, 52, clock_fn)(s->world);
        double a = AT(float, fade, 8), b = AT(float, fade, 12);
        if (end <= start || now >= end) lua_pushnumber(L, b);
        else if (now <= start) lua_pushnumber(L, a);
        else lua_pushnumber(L, a + (b - a) * ((double)now - start) / ((double)end - start));
    }
    return 1;
}

static int l_sound_volume(lua_State *L)
{
    return fade_value(L, "volume", 0x20ac);
}

static int l_sound_pitch(lua_State *L)
{
    return fade_value(L, "pitch", 0x20bc);
}

static int l_sound_is_playing(lua_State *L)
{
    sound_instance *s = sound_arg(L, "is_playing");
    return result(L, s && SLOT(s->world, 14, valid_fn)(s->world, s->handle) &&
                     !SLOT(s->world, 15, valid_fn)(s->world, s->handle));
}

static int l_sound_amplitude(lua_State *L)
{
    sound_instance *s = sound_arg(L, "amplitude");
    if (s) lua_pushnumber(L, SLOT(s->world, 22, level_fn)(s->world, s->handle));
    else lua_pushnil(L);
    return 1;
}

static int l_sound_is_audible(lua_State *L)
{
    sound_instance *s = sound_arg(L, "is_audible");
    void *l = s ? listener(s->world, s->listener) : NULL;
    return result(L, l && SLOT(s->world, 39, audible_fn)(s->world, l, &s->handle));
}

typedef struct audio_environment {
    const char *bus, *gun;
    float transition, aux, dry;
    unsigned char override_listener;
} audio_environment;
typedef int (*area_fn)(sound_world, const float *);
typedef const char **(*bus_fn)(sound_world, const char **, int);
typedef unsigned char (*env_fn)(sound_world, int, const char **, const char *, float *, float *, float *, unsigned char);
typedef void (*door_fn)(sound_world, int, float);
typedef struct world_change {
    struct world_change *next;
    sound_world world;
    int id, door;
    audio_environment env;
    float openness;
} world_change;
static world_change *g_changes;

static int valid_index(sound_world w, int id, int door)
{
    return w && id >= 0 && id < AT(int, w, door ? 0x130 : 0x118);
}

static void read_env(sound_world w, int id, audio_environment *e)
{
    /* Slot 37 reads just soundBus. Preserve the switch and all four
     * remaining fields from the same soundEnvironment_t (stride 32). */
    *e = AT(audio_environment *, w, 0x110)[id];
    SLOT(w, 37, bus_fn)(w, &e->bus, id);
}

static int write_env(sound_world w, int id, audio_environment *e)
{
    return SLOT(w, 36, env_fn)(w, id, &e->bus, e->gun, &e->transition, &e->aux, &e->dry, e->override_listener);
}

static int save_change(sound_world w, int id, int door)
{
    world_change *c;
    for (c = g_changes; c; c = c->next)
        if (c->world == w && c->door == door && c->id == id) return 1;
    c = calloc(1, sizeof *c);
    if (!c) return 0;
    c->world = w;
    c->id = id;
    c->door = door;
    if (door) c->openness = AT(float *, w, 0x128)[id];
    else read_env(w, id, &c->env);
    c->next = g_changes;
    g_changes = c;
    return 1;
}

static int area_id(lua_State *L, sound_world w)
{
    float p[3];
    sh_script_api_check_vec(L, 1, "area_environment", "position", p);
    /* Slot 35 selects a reverb area (BSP type 0). Slot 41 searches
     * nearby points for a sound door (type 2), a separate index space. */
    return w ? SLOT(w, 35, area_fn)(w, p) : -1;
}

static int l_audio_area_environment(lua_State *L)
{
    sound_world w = world();
    int id = area_id(L, w);
    audio_environment e;
    if (!valid_index(w, id, 0)) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    read_env(w, id, &e);
    lua_createtable(L, 0, 6);
    lua_pushstring(L, e.bus); lua_setfield(L, -2, "bus");
    lua_pushstring(L, e.gun); lua_setfield(L, -2, "gun_environment");
    field_number(L, "transition", e.transition);
    field_number(L, "aux", e.aux);
    field_number(L, "dry", e.dry);
    lua_pushboolean(L, e.override_listener); lua_setfield(L, -2, "override_listener");
    return 1;
}

static int l_audio_set_area_environment(lua_State *L)
{
    sound_world w = world();
    int id = area_id(L, w);
    audio_environment e;
    const char *bus = luaL_checkstring(L, 2);
    if (!valid_index(w, id, 0) || !g_ae->intern) return result(L, 0);
    read_env(w, id, &e);
    e.transition = option(L, 3, "transition", e.transition);
    e.aux = option(L, 3, "aux", e.aux);
    e.dry = option(L, 3, "dry", e.dry);
    e.override_listener = (unsigned char)flag(L, 3, "override_listener", e.override_listener);
    if (e.transition < 0 || e.aux < 0 || e.aux > 1 || e.dry < 0 || e.dry > 1)
        return sh_script_refuse(L, "Use a nonnegative transition and gains between 0 and 1.");
    if (!lua_isnoneornil(L, 3)) {
        lua_getfield(L, 3, "gun_environment");
        e.gun = luaL_optstring(L, -1, e.gun);
    }
    if (!save_change(w, id, 0)) return result(L, 0);
    g_ae->intern(&e.bus, bus);
    return result(L, write_env(w, id, &e));
}

static int door_id(lua_State *L)
{
    const sh_script_engine *se = sh_script_api_engine();
    if (lua_isinteger(L, 1)) {
        lua_Integer n = lua_tointeger(L, 1);
        return n >= 0 && n <= INT_MAX ? (int)n : -1;
    }
    {
        void *e = sh_script_api_entity(L, 1, "portal_openness", NULL);
        return e && se && se->is_class && se->is_class(e, "idSoundDoor") ? AT(int, e, 3224) : -1;
    }
}

static int l_audio_portal_openness(lua_State *L)
{
    sound_world w = world();
    int id = door_id(L);
    if (valid_index(w, id, 1)) lua_pushnumber(L, AT(float *, w, 0x128)[id]);
    else lua_pushnil(L);
    return 1;
}

static int l_audio_set_portal_openness(lua_State *L)
{
    sound_world w = world();
    int id = door_id(L);
    float value = unit(L, 2, "openness");
    if (!valid_index(w, id, 1) || !save_change(w, id, 1)) return result(L, 0);
    SLOT(w, 42, door_fn)(w, id, value);
    return result(L, 1);
}

typedef uint64_t *(*query_fn)(sound_world, uint64_t *, int, const float *);
typedef unsigned char (*ready_fn)(sound_world, const uint64_t *);
typedef unsigned char (*distance_fn)(sound_world, const uint64_t *, float *);
typedef void (*release_fn)(sound_world, const uint64_t *);
static struct {
    sound_world world;
    uint64_t key;
    audio_callback cb;
} g_query;

static int l_audio_occluded_distance(lua_State *L)
{
    sound_world w = world();
    void *l;
    float p[3];
    sh_script_api_check_vec(L, 1, "audio.occluded_distance", "position", p);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!w || g_query.key || AT(uint64_t, w, 0x9ff0)) return result(L, 0);
    l = listener(w, (int)luaL_optinteger(L, 3, -1));
    if (!l) return result(L, 0);
    callback_ref(L, 2, &g_query.cb);
    g_query.world = w;
    SLOT(w, 43, query_fn)(w, &g_query.key, AT(int, l, 0x40), p);
    if (!g_query.key) luaL_unref(L, LUA_REGISTRYINDEX, g_query.cb.ref);
    return result(L, g_query.key != 0);
}

typedef struct event_info {
    uint32_t id;
    const char *name, *group, *bus, *attenuation;
    unsigned char looping, sfx, ignore_dry, flat, streaming;
    float min_duration, max_duration, max_attenuation;
    int priority, limit;
} event_info;
typedef char event_info_stride[sizeof(event_info) == 0x48 ? 1 : -1];

static int l_audio_event_info(lua_State *L)
{
    void *sys = g_ae && g_ae->system ? g_ae->system() : NULL;
    const event_info *e = NULL;
    uint32_t id = event_id(L, 1);
    if (sys && id) {
        int i, n = AT(int, sys, 0x390);
        const event_info *all = AT(const event_info *, sys, 0x388);
        /* Slot 21 requires an idStr. Both Lua forms already give us the Wwise ID. */
        for (i = 0; all && i < n; i++) if (all[i].id == id) { e = all + i; break; }
    }
    if (!e) return sh_script_gone(L, SH_SCRIPT_GONE_QUERY);
    lua_createtable(L, 0, 15);
#define INFO(key, push, member) do { lua_push##push(L, e->member); lua_setfield(L, -2, key); } while (0)
    INFO("id", integer, id);
    INFO("name", string, name);
    INFO("group", string, group);
    INFO("bus", string, bus);
    INFO("attenuation", string, attenuation);
    INFO("looping", boolean, looping);
    INFO("is_sfx", boolean, sfx);
    INFO("is_2d", boolean, flat);
    INFO("streaming", boolean, streaming);
    INFO("ignore_dry", boolean, ignore_dry);
    INFO("min_duration", number, min_duration);
    INFO("max_duration", number, max_duration);
    INFO("max_attenuation", number, max_attenuation);
    INFO("priority", integer, priority);
    INFO("limit", integer, limit);
#undef INFO
    return 1;
}

static voice_owner *voice(lua_State *L, uint32_t id)
{
    int i;
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++)
        if (id && g_voices[i].id == id && owned(g_voices[i].salt, sh_script_salt(L))
            && sh_audio_mixer_is_playing(id)) return g_voices + i;
    return NULL;
}

static void forget_voice(voice_owner *v)
{
    if (v->id && v->spawn != SH_SCRIPT_SPAWN_ID_NONE) g_nent_voices--;
    v->id = 0;
}

static int play_samples(lua_State *L, sh_audio_pcm *pcm, sh_audio_play_opts *opts, uint32_t spawn)
{
    int i;
    uint32_t id = sh_audio_mixer_play_pcm_take(pcm->samples, pcm->frame_count, pcm->sample_rate, pcm->channels, opts);
    if (!id) return started(L, 0);
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        voice_owner *v = g_voices + i;
        if (v->id && sh_audio_mixer_is_playing(v->id)) continue;
        forget_voice(v);
        v->id = id;
        v->spawn = spawn;
        v->salt = sh_script_salt(L);
        if (spawn != SH_SCRIPT_SPAWN_ID_NONE) g_nent_voices++;
        return started(L, id);
    }
    sh_audio_mixer_stop_voice(id, 0);
    return started(L, 0);
}

static int playback_options(lua_State *L, int idx, sh_audio_play_opts *o, uint32_t *spawn, int speech)
{
    memset(o, 0, sizeof *o);
    *spawn = SH_SCRIPT_SPAWN_ID_NONE;
    o->volume = option(L, idx, "volume", 1);
    o->pitch = option(L, idx, speech ? "playback_pitch" : "pitch", 1);
    o->loop = flag(L, idx, "loop", 0);
    o->min_dist = option(L, idx, "min_dist", 0);
    o->max_dist = option(L, idx, "max_dist", 0);
    o->seek = option(L, idx, "seek", 0);
    if (o->seek < 0) luaL_error(L, "Use a nonnegative playback time in seconds");
    if (lua_isnoneornil(L, idx)) return 1;
    lua_getfield(L, idx, "position");
    if (sh_script_api_opt_vec(L, -1, "audio", "position", o->pos)) o->is_3d = o->has_pos = 1;
    lua_pop(L, 1);
    if (lua_getfield(L, idx, "entity") != LUA_TNIL) {
        void *ent = sh_script_api_entity(L, -1, "audio", NULL);
        if (!ent) return 0;
        apply_entity_3d_opt(ent, o, spawn);
    }
    lua_pop(L, 1);
    return 1;
}

static int l_audio_play_pcm(lua_State *L)
{
    sh_audio_pcm pcm = {0};
    sh_audio_play_opts opts;
    uint32_t spawn;
    lua_Integer rate = luaL_checkinteger(L, 2);
    size_t i, n;
    const unsigned char *bytes = NULL;
    float channels;
    if (rate < SH_AUDIO_DECODE_MIN_RATE || rate > SH_AUDIO_DECODE_MAX_RATE)
        return sh_script_refuse(L, "Use a sample rate from 4000 to 192000 Hz.");
    if (!playback_options(L, 3, &opts, &spawn, 0)) return started(L, 0);
    channels = option(L, 3, "channels", 1);
    if (channels != 1 && channels != 2) return sh_script_refuse(L, "Supply one or two interleaved channels.");
    if (lua_type(L, 1) == LUA_TSTRING) {
        bytes = (const unsigned char *)lua_tolstring(L, 1, &n);
        if (n & 1) return sh_script_refuse(L, "Supply complete little-endian 16-bit samples.");
        n /= 2;
    } else {
        luaL_checktype(L, 1, LUA_TTABLE);
        n = lua_rawlen(L, 1);
    }
    if (!n || n > UINT32_MAX || n % (size_t)channels)
        return sh_script_refuse(L, "Supply at least one complete PCM frame.");
    pcm.channels = (uint16_t)channels;
    pcm.sample_rate = (uint32_t)rate;
    pcm.frame_count = (uint32_t)n / pcm.channels;
    pcm.samples = malloc(n * sizeof(float));
    if (!pcm.samples) return started(L, 0);
    for (i = 0; i < n; i++) {
        if (bytes) pcm.samples[i] = (int16_t)(bytes[i*2] | (bytes[i*2+1] << 8)) / 32768.f;
        else {
            int type = lua_rawgeti(L, 1, (lua_Integer)i + 1);
            double v = lua_tonumber(L, -1);
            lua_pop(L, 1);
            if (type != LUA_TNUMBER || !(v >= -1 && v <= 1)) {
                free(pcm.samples);
                return sh_script_refuse(L, "Use PCM sample values between -1 and 1.");
            }
            pcm.samples[i] = (float)v;
        }
    }
    return play_samples(L, &pcm, &opts, spawn);
}

static int l_audio_play_wav(lua_State *L)
{
    const char *path = sh_script_api_check_text(L, 1, "audio.play_wav", "path", 240);
    const char *salt = sh_script_salt(L);
    sh_audio_pcm pcm;
    sh_audio_play_opts opts;
    uint32_t track_sid;
    uint8_t *bytes = NULL;
    size_t len = 0;
    int dec;
    if (!playback_options(L, 2, &opts, &track_sid, 0)) return started(L, 0);

    if (!g_ae || !g_ae->read_asset || !salt || !salt[0]) {
        return started(L, 0);
    }
    if (!g_ae->read_asset(salt, path, &bytes, &len) || !bytes || len == 0) {
        if (bytes) {
            if (g_ae->free_asset) g_ae->free_asset(bytes);
            else free(bytes);
        }
        return started(L, 0);
    }

    dec = sh_audio_decode(bytes, len, &pcm);
    if (g_ae->free_asset) g_ae->free_asset(bytes);
    else free(bytes);

    if (dec != SH_AUDIO_DECODE_OK) {
        return started(L, 0);
    }

    return play_samples(L, &pcm, &opts, track_sid);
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
    if (!playback_options(L, 2, &opts, &track_sid, 0)) return started(L, 0);

    if (!salt || !salt[0]) {
        return started(L, 0);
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
            return started(L, 0);
        }
        from_engine = 1;
    }

    dec = sh_audio_decode(bytes, len, &pcm);
    if (from_engine && g_ae && g_ae->free_asset) g_ae->free_asset(bytes);
    else free(bytes);

    if (dec != SH_AUDIO_DECODE_OK) {
        return started(L, 0);
    }

    return play_samples(L, &pcm, &opts, track_sid);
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

    if (!text || tlen == 0) {
        return started(L, 0);
    }

    memset(&spec, 0, sizeof spec);
    if (tlen >= sizeof spec.text) tlen = sizeof spec.text - 1;
    memcpy(spec.text, text, tlen);
    spec.text[tlen] = 0;
    spec.rate = 0;
    spec.pitch = 0;
    spec.volume = 100;
    spec.sample_rate = 24000;

    if (!playback_options(L, 2, &opts, &track_sid, 1)) return started(L, 0);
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
            return started(L, 0);
        }
    }

    dec = sh_audio_decode(bytes, len, &pcm);
    if (from_engine && g_ae && g_ae->free_asset) g_ae->free_asset(bytes);
    else free(bytes);

    if (dec != SH_AUDIO_DECODE_OK) {
        return started(L, 0);
    }

    return play_samples(L, &pcm, &opts, track_sid);
}

static int l_audio_stop_voice(lua_State *L)
{
    uint32_t id = audio_id(L, 1);
    return result(L, voice(L, id) && sh_audio_mixer_stop_voice(id, duration_ms(L, 2)));
}

static int l_audio_stop_all_voices(lua_State *L)
{
    int i, ms = duration_ms(L, 1);
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++)
        if (g_voices[i].id && owned(g_voices[i].salt, sh_script_salt(L)))
            sh_audio_mixer_stop_voice(g_voices[i].id, ms);
    /* The shared 2D bus can be closed once no other mod is using it. */
    if (!sh_audio_mixer_active_count()) sh_audio_mixer_stop_all(ms);
    return result(L, 1);
}

static int l_audio_set_voice_volume(lua_State *L)
{
    uint32_t id = audio_id(L, 1);
    return result(L, voice(L, id) && sh_audio_mixer_set_volume(id, number(L, 2, "volume")));
}

static int l_audio_set_voice_pitch(lua_State *L)
{
    uint32_t id = audio_id(L, 1);
    return result(L, voice(L, id) && sh_audio_mixer_set_pitch(id, number(L, 2, "pitch")));
}

static int l_audio_is_voice_playing(lua_State *L)
{
    return result(L, voice(L, audio_id(L, 1)) != NULL);
}

static int voice_read(lua_State *L, int what)
{
    sh_audio_voice_state s;
    uint32_t id = audio_id(L, 1);
    double seek = -1;
    if (!what && sh_script_api_opt_number(L, 2, "audio.voice_state", "seek", &seek) && seek < 0)
        return sh_script_refuse(L, "Use a nonnegative playback time in seconds.");
    if (!voice(L, id) || !sh_audio_mixer_voice_state(id, seek, &s)) lua_pushnil(L);
    else if (what) lua_pushnumber(L, what == 1 ? s.volume : s.pitch);
    else {
        lua_createtable(L, 0, 7);
        lua_pushboolean(L, 1); lua_setfield(L, -2, "playing");
        lua_pushboolean(L, s.loop); lua_setfield(L, -2, "loop");
        field_number(L, "volume", s.volume);
        field_number(L, "pitch", s.pitch);
        field_number(L, "time", s.time);
        field_number(L, "length", s.length);
        field_number(L, "level", s.level);
    }
    return 1;
}

static int l_audio_voice_volume(lua_State *L)
{
    return voice_read(L, 1);
}

static int l_audio_voice_pitch(lua_State *L)
{
    return voice_read(L, 2);
}

static int l_audio_voice_state(lua_State *L)
{
    return voice_read(L, 0);
}

static void update_world(const char *closing)
{
    sound_world w = world();
    sound_instance **at = &g_sounds;
    while (*at) {
        sound_instance *s = *at;
        int alive = sound_valid(s, w);
        if (alive && !(closing && owned(s->salt, closing)) &&
            (!s->fading || (int)((unsigned)SLOT(w, 52, clock_fn)(w) - s->stop_at) < 0)) {
            at = &s->next;
            continue;
        }
        if (alive) SLOT(w, 18, stop_fn)(w, s->handle);
        *at = s->next;
        free(s);
    }
    if (g_query.key && (!closing || owned(g_query.cb.salt, closing))) {
        audio_callback cb = g_query.cb;
        float distance = -1;
        if (w && w == g_query.world && AT(uint64_t, w, 0x9ff0) == g_query.key) {
            if (!closing && (!SLOT(w, 45, ready_fn)(w, &g_query.key) ||
                             !SLOT(w, 44, distance_fn)(w, &g_query.key, &distance))) return;
            SLOT(w, 46, release_fn)(w, &g_query.key);
        }
        memset(&g_query, 0, sizeof g_query);
        if (!closing) deliver(cb, 0, distance);
    }
}

void sh_script_audio_tick(void)
{
    const sh_script_engine *se = sh_script_api_engine();
    int i;
    sh_audio_mixer_reclaim();
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        voice_owner *v = g_voices + i;
        if (!v->id) continue;
        if (!sh_audio_mixer_is_playing(v->id)) forget_voice(v);
        else if (v->spawn != SH_SCRIPT_SPAWN_ID_NONE && se && se->resolve && se->origin) {
            void *e = se->resolve(v->spawn);
            float p[3];
            if (e && se->origin(e, p)) sh_audio_mixer_set_voice_position(v->id, p);
        }
    }
    /* Detach before calling Lua. The callback may post another event or
     * stop its mod, which can change every pending entry. */
    for (i = g_ntracked_playing - 1; i >= 0; i--) {
        if (i < g_ntracked_playing && InterlockedCompareExchange(&g_events[i]->ended, 0, 0)) {
            audio_callback cb = g_events[i]->cb;
            uint32_t pid = g_tracked_playing[i];
            remove_event(i);
            deliver(cb, 1, pid);
        }
    }
    update_world(NULL);
}

static void audio_close_mod(const char *salt)
{
    int i;
    for (i = g_ntracked_playing - 1; i >= 0; i--) {
        audio_event *e = g_events[i];
        if (!owned(e->cb.salt, salt)) continue;
        if (g_ae && g_ae->cancel_end) g_ae->cancel_end(g_tracked_playing[i]);
        if (!InterlockedCompareExchange(&e->ended, 0, 0) && g_ae && g_ae->stop_playing &&
            !g_ae->stop_playing(g_tracked_playing[i], 0)) g_restore_failures++;
        remove_event(i);
    }
    for (i = 0; i < SH_AUDIO_MIXER_MAX_VOICES; i++) {
        voice_owner *v = g_voices + i;
        if (v->id && owned(v->salt, salt)) {
            sh_audio_mixer_stop_voice(v->id, 0);
            forget_voice(v);
        }
    }
    if (salt) update_world(salt);
    for (i = 0; i < g_ntracked_objs;) {
        if (owned(g_tracked_objs[i].salt, salt) && drop_object(i)) continue;
        i++;
    }
}

static int audio_census(void)
{
    int n = g_restore_failures;
    g_restore_failures = 0;
    return n;
}

void sh_script_audio_reset(void)
{
    sound_world w = world();
    audio_close_mod(NULL);
    sh_audio_mixer_reset();
    if (g_query.key && w && g_query.world == w && AT(uint64_t, w, 0x9ff0) == g_query.key)
        SLOT(w, 46, release_fn)(w, &g_query.key);
    memset(&g_query, 0, sizeof g_query);
    while (g_sounds) {
        sound_instance *s = g_sounds;
        if (sound_valid(s, w)) SLOT(w, 18, stop_fn)(w, s->handle);
        g_sounds = s->next;
        free(s);
    }
    while (g_changes) {
        world_change *c = g_changes;
        if (c->world == w && valid_index(w, c->id, c->door)) {
            if (c->door) SLOT(w, 42, door_fn)(w, c->id, c->openness);
            else if (!write_env(w, c->id, &c->env)) g_restore_failures++;
        }
        g_changes = c->next;
        free(c);
    }
    while (g_baselines) {
        mix_baseline *b = g_baselines;
        if (!g_ae || !(b->is_state ? g_ae->set_state(b->key, b->state)
                                  : g_ae->set_rtpc(b->name, b->value, SH_AUDIO_GAMEOBJ_GLOBAL, 0)))
            g_restore_failures++;
        g_baselines = b->next;
        free(b);
    }
    g_restore_failures += g_ntracked_objs;
    g_ntracked_objs = g_obj_cap = 0;
    free(g_tracked_objs);
    g_tracked_objs = NULL;
    if (g_pcm_cb_owned && g_pcm_cb_slots) {
        g_pcm_cb_slots[0] = g_pcm_cb_slots[1] = g_pcm_cb_slots[2] = NULL;
        g_pcm_cb_owned = 0;
    }
}

#include "script_api_audio.gen.h"

void sh_script_audio_register(void)
{
    static const sh_script_teardown_ops teardown = { NULL, audio_census, NULL, audio_close_mod, sh_script_audio_reset };
    static const sh_script_handle_ops sounds = { sound_object };
    if (g_audio_registered) return;
    g_audio_registered = 1;
    sh_audio_world_register();
    sh_script_api_add_rows(k_api_audio, K_API_AUDIO_COUNT);
    sh_script_handle_kind_ops(SH_API_KIND_SOUND, &sounds);
    sh_script_teardown_owner(SH_API_TEARDOWN_AUDIO, &teardown);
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
    if (!g_ak_set_state || !gid) return 0;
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

/* AK_EndOfEvent is delivered on Wwise's thread. AkCallbackInfo starts
 * with the cookie, which belongs to the pending event until cancellation. */
static int (*g_query_state)(const char *, uint32_t *);
static int (*g_query_rtpc)(const char *, uint64_t, float *, int *);
static void (*g_cancel)(uint32_t);
static int (*g_action)(uint32_t, int, uint64_t, int, int, uint32_t);
static int (*g_aux)(uint64_t, const sh_audio_send *, uint32_t);
static int (*g_dry)(uint64_t, float);
static int (*g_occ)(uint64_t, uint32_t, float, float);
static int (*g_scale)(uint64_t, float);
static void (*g_intern)(const char **, const char *);
static void *g_system;

static void end_event(unsigned type, volatile LONG **info)
{
    if (type == 1 && info && *info) InterlockedExchange(*info, 1);
}

static uint32_t eng_post_end(uint32_t id, uint64_t obj, volatile LONG *ended)
{
    return g_ak_post_event && g_cancel ? g_ak_post_event(id, obj, 1, (void *)end_event, (void *)ended, 0, NULL, 0) : 0;
}

static void eng_cancel(uint32_t pid)
{
    if (g_cancel) g_cancel(pid);
}

static int eng_state(const char *group, uint32_t *value)
{
    return g_query_state && *group && g_query_state(group, value) == 1;
}

static int eng_rtpc(const char *name, uint64_t obj, float *value)
{
    int scope = obj == SH_AUDIO_GAMEOBJ_GLOBAL ? 1 : 2;
    return g_query_rtpc && *name && g_query_rtpc(name, obj, value, &scope) == 1 && scope != 3;
}

static int eng_action(uint32_t ev, int action, uint64_t obj, int ms, int curve, uint32_t pid)
{
    return g_action && g_action(ev, action, obj, ms, curve, pid) == 1;
}

static int eng_aux(uint64_t obj, const sh_audio_send *s, uint32_t n)
{
    return g_aux && g_aux(obj, s, n) == 1;
}

static int eng_dry(uint64_t obj, float v)
{
    return g_dry && g_dry(obj, v) == 1;
}

static int eng_occ(uint64_t obj, uint32_t listener_id, float obstruction, float occlusion)
{
    return g_occ && g_occ(obj, listener_id, obstruction, occlusion) == 1;
}

static int eng_scale(uint64_t obj, float scale)
{
    return g_scale && g_scale(obj, scale) == 1;
}

static int eng_rtpc_fade(const char *name, float val, uint64_t obj, int ms, int curve, int bypass)
{
    return g_ak_set_rtpc && g_ak_set_rtpc(name, val, obj, ms, curve, (unsigned char)bypass) == 1;
}

static int eng_stop_fade(uint32_t pid, int ms, int curve)
{
    if (!g_ak_stop_playing) return 0;
    g_ak_stop_playing(pid, ms, curve);
    return 1;
}

static void *eng_system(void)
{
    return g_system;
}

static void eng_intern(const char **dest, const char *s)
{
    if (g_intern) g_intern(dest, s);
}

static const char *eng_shader_name(const void *shader)
{
    return AT(const char *, shader, 8);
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
    eng_own_event,
    eng_post_end, eng_cancel, eng_state, eng_rtpc, eng_action, eng_aux, eng_dry, eng_occ, eng_scale,
    eng_rtpc_fade, eng_stop_fade, eng_system, eng_intern, eng_shader_name, sh_script_net_play_ai_sound
};

int sh_script_audio_install(const uint8_t *module_base)
{
    sig_result r;
    int ok = 0;
    if (!module_base) return 0;
    if (sh_sig_resolve_id(module_base, SH_SIG_AkGetIDFromString, &r) == SIG_OK) {
        g_ak_get_id = (ak_get_id_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkPostEvent, &r) == SIG_OK) {
        g_ak_post_event = (ak_post_event_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkStopPlayingID, &r) == SIG_OK) {
        g_ak_stop_playing = (ak_stop_playing_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkStopAll, &r) == SIG_OK) {
        g_ak_stop_all = (ak_stop_all_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkSetRTPCValue, &r) == SIG_OK) {
        g_ak_set_rtpc = (ak_set_rtpc_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkSetState, &r) == SIG_OK) {
        g_ak_set_state = (ak_set_state_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkSetSwitch, &r) == SIG_OK) {
        g_ak_set_switch = (ak_set_switch_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkRegisterGameObj, &r) == SIG_OK) {
        g_ak_reg_obj = (ak_reg_obj_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkUnregisterGameObj, &r) == SIG_OK) {
        g_ak_unreg_obj = (ak_unreg_obj_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkSetPosition, &r) == SIG_OK) {
        g_ak_set_pos = (ak_set_pos_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkAudioInputExecCall, &r) == SIG_OK) {
        const uint8_t *site = (const uint8_t *)r.addr + 3; /* FF 15 <disp32> */
        if (site[0] == 0xFF && site[1] == 0x15) {
            int32_t disp = 0;
            memcpy(&disp, site + 2, 4);
            g_pcm_cb_slots = (void **)(site + 6 + disp);
            ok++;
        }
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_AkLoadBankSync, &r) == SIG_OK) {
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
#define AUDIO_BIND(var, name) do { \
    if (sh_sig_resolve_id(module_base, SH_SIG_##name, &r) == SIG_OK) \
        memcpy(&(var), &r.addr, sizeof(var)); \
} while (0)
    AUDIO_BIND(g_query_state, AkQueryGetState);
    AUDIO_BIND(g_query_rtpc, AkQueryGetRTPCValue);
    AUDIO_BIND(g_cancel, AkCancelEventCallback);
    AUDIO_BIND(g_action, AkExecuteActionOnEvent);
    AUDIO_BIND(g_aux, AkSetGameObjectAuxSendValues);
    AUDIO_BIND(g_dry, AkSetGameObjectOutputBusVolume);
    AUDIO_BIND(g_occ, AkSetObjectObstructionAndOcclusion);
    AUDIO_BIND(g_scale, AkSetAttenuationScalingFactor);
    AUDIO_BIND(g_intern, IdStrAssign);
#undef AUDIO_BIND
    if (sh_sig_resolve_id(module_base, SH_SIG_SoundWorldGetSoundTime, &r) == SIG_OK) {
        /* The signature includes the LEA of idSoundSystemLocal at +0x24. */
        const uint8_t *end = (const uint8_t *)r.addr + 0x2b;
        int32_t disp;
        memcpy(&disp, end - 4, sizeof disp);
        g_system = (void *)(end + disp);
    }
    sh_script_audio_set_engine(&k_audio_engine);
    sh_script_audio_register();
    if (ok >= 10)
        backend_log("SCRIPTS: Wwise audio, AkAudioInput mixer & in-memory sysbank seam resolved");
    return ok >= 10;
}

#endif /* SH_SCRIPT_PURE */
