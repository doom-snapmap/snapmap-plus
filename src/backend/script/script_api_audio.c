/* script_api_audio.c -- Wwise Audio, Music & AkAudioInput PCM synthesis seam.
 * Strictly map-isolated: every playing ID and custom game object registered by
 * Lua is tracked and torn down on map_end (sh_script_audio_reset).
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_audio.h"
#include "script_api_common.h"

#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#endif

#define TRACKED_PLAYING_MAX 256
#define TRACKED_OBJ_MAX     64

static const sh_script_audio_engine *g_ae;
static int      g_audio_registered;
static uint32_t g_tracked_playing[TRACKED_PLAYING_MAX];
static int      g_ntracked_playing;
static uint64_t g_tracked_objs[TRACKED_OBJ_MAX];
static int      g_ntracked_objs;
static void   **g_pcm_cb_slots; /* [0]=Execute, [1]=GetFormat, [2]=GetGain */
static int      g_pcm_cb_owned;

void sh_script_audio_set_engine(const sh_script_audio_engine *engine) { g_ae = engine; }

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

void sh_script_audio_reset(void)
{
    int i;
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

static uint64_t opt_game_obj(lua_State *L, int idx, const char *call)
{
    int t = lua_type(L, idx);
    if (t == LUA_TNONE || t == LUA_TNIL) return SH_AUDIO_GAMEOBJ_GLOBAL;
    if (t == LUA_TNUMBER) return (uint64_t)lua_tointeger(L, idx);
    {
        void *ent = sh_script_api_entity(L, idx, call, NULL);
        uint64_t id;
        if (!ent || !g_ae || !g_ae->entity_game_obj) return SH_AUDIO_GAMEOBJ_GLOBAL;
        id = g_ae->entity_game_obj(ent);
        if (id == 0) id = SH_AUDIO_GAMEOBJ_ENT0;
        if (id == SH_AUDIO_GAMEOBJ_ENT0 && !is_tracked_obj(id) && g_ae->register_obj) {
            if (g_ae->register_obj(id, 1)) track_obj(id);
        }
        return id;
    }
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
    } else {
        const char *name = luaL_checkstring(L, 1);
        if (g_ae && g_ae->id_from_string) ev_id = g_ae->id_from_string(name);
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

static void open_audio_global(lua_State *L)
{
    lua_newtable(L);
    lua_pushcfunction(L, l_audio_id);             lua_setfield(L, -2, "id");
    lua_pushcfunction(L, l_audio_post_event);     lua_setfield(L, -2, "post_event");
    lua_pushcfunction(L, l_audio_stop_playing);   lua_setfield(L, -2, "stop_playing");
    lua_pushcfunction(L, l_audio_stop_all);       lua_setfield(L, -2, "stop_all");
    lua_pushcfunction(L, l_audio_set_rtpc);       lua_setfield(L, -2, "set_rtpc");
    lua_pushcfunction(L, l_audio_set_state);      lua_setfield(L, -2, "set_state");
    lua_pushcfunction(L, l_audio_set_switch);     lua_setfield(L, -2, "set_switch");
    lua_pushcfunction(L, l_audio_register_obj);   lua_setfield(L, -2, "register_obj");
    lua_pushcfunction(L, l_audio_unregister_obj); lua_setfield(L, -2, "unregister_obj");
    lua_pushcfunction(L, l_audio_set_position);   lua_setfield(L, -2, "set_position");
    lua_pushcfunction(L, l_audio_pcm_available);  lua_setfield(L, -2, "pcm_available");
    lua_setglobal(L, "audio");
}

void sh_script_audio_register(void)
{
    if (g_audio_registered) return;
    g_audio_registered = 1;
    sh_script_api_add_opener(open_audio_global);
    sh_script_api_add_closer(sh_script_audio_reset);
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

static int eng_pcm_available(void) { return g_pcm_cb_slots != NULL; }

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
    eng_pcm_available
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
    sh_script_audio_set_engine(&k_audio_engine);
    sh_script_audio_register();
    if (ok >= 10)
        backend_log("SCRIPTS: Wwise audio & AkAudioInput PCM seam resolved");
    return ok >= 10;
}

#endif /* SH_SCRIPT_PURE */
