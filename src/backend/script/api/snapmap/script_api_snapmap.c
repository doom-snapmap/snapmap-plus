/* script_api_snapmap.c -- Universal SnapMap Action interception
 * (on.before_snapmap_action), Timeline playback control, and Encounter linking.
 * Pure half builds standalone under SH_SCRIPT_PURE. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "script_api_snapmap.h"
#include "../../world_modules_registry.h"
#include "../../script_api_common.h"
#include "../../script_api_reflect.h"
#include <stdio.h>

#ifndef SH_SCRIPT_PURE
#include "../../../backend_log.h"
#include "../../../hook.h"
#include "../../../timeline_tile.h"
#include "../../script_hook_sites.h"
#endif

#define TL_DYN_CACHE_MAX 64

typedef struct paused_tl {
    uint32_t id;
    int elapsed_ms;
    struct paused_tl *next;
} paused_tl;

#ifndef SH_SCRIPT_PURE
typedef struct tl_dyn_entry {
    void   *comp;
    void   *tracks;
    int32_t ntracks;
    int     has_dynamic;
    int     player_idx[SH_TL_MAX_DYNAMIC_TRACKS];
} tl_dyn_entry;
static tl_dyn_entry g_tl_dyn_cache[TL_DYN_CACHE_MAX];
static int          g_ntl_dyn_cache;
#endif

static const sh_script_snapmap_engine *g_sme;
static int       g_sm_registered;
static paused_tl *g_paused;

void sh_script_snapmap_set_engine(const sh_script_snapmap_engine *engine) { g_sme = engine; }

/* A delayed action owns its parameters until the engine delivers it. Keep
 * spawn IDs, never pointers into a previous map or a reused entity slot. */
typedef struct private_action {
    uint32_t id;
    int configured;
    struct private_action *next;
} private_action;

static private_action *g_actions;

void sh_script_snapmap_reset(void)
{
    const sh_script_engine *e = sh_script_api_engine();
    while (g_actions) {
        private_action *p = g_actions;
        void *ent = e && e->resolve ? e->resolve(p->id) : NULL;
        g_actions = p->next;
        if (ent) sh_script_api_post(ent, "remove", NULL, 0);
        free(p);
    }
    while (g_paused) {
        paused_tl *entry = g_paused;
        g_paused = entry->next;
        free(entry);
    }
#ifndef SH_SCRIPT_PURE
    g_ntl_dyn_cache = 0;
#endif
}

#ifndef SH_SCRIPT_PURE
/* Pauses follow a spawn, even when a later Timeline reuses its slot. */
static paused_tl **paused_slot(void *ent)
{
    const sh_script_engine *e = sh_script_api_engine();
    uint32_t id = e && e->spawn_id ? e->spawn_id(ent) : SH_SCRIPT_SPAWN_ID_NONE;
    paused_tl **at = &g_paused;
    while (*at && (*at)->id != id) at = &(*at)->next;
    return at;
}

static int paused_set(void *ent, int ms)
{
    const sh_script_engine *e = sh_script_api_engine();
    paused_tl **at = paused_slot(ent);
    if (!*at) {
        uint32_t id = e && e->spawn_id ? e->spawn_id(ent) : SH_SCRIPT_SPAWN_ID_NONE;
        if (id == SH_SCRIPT_SPAWN_ID_NONE || !(*at = calloc(1, sizeof **at))) return 0;
        (*at)->id = id;
    }
    (*at)->elapsed_ms = ms;
    return 1;
}

static void paused_remove(void *ent)
{
    paused_tl **at = paused_slot(ent);
    paused_tl *p = *at;
    if (!p) return;
    *at = p->next;
    free(p);
}
#endif

/* ---- on.before_snapmap_action dispatch ---------------------------------------- */

typedef struct sm_action_ctx {
    uint32_t    action_sid;
    uint32_t    activator_sid;
    const char *def_name;
    const char *class_name;
    const char *text;
    int         cancel;
} sm_action_ctx;

static int push_sm_action(lua_State *L, void *ud)
{
    sm_action_ctx *c = (sm_action_ctx *)ud;
    sh_script_handle ha = c->action_sid != SH_SCRIPT_SPAWN_ID_NONE ? sh_script_handles_find(c->action_sid, NULL) : 0;
    sh_script_handle hv = c->activator_sid != SH_SCRIPT_SPAWN_ID_NONE ? sh_script_handles_find(c->activator_sid, NULL) : 0;
    if (!ha && c->action_sid != SH_SCRIPT_SPAWN_ID_NONE) ha = sh_script_handles_ref(c->action_sid);
    if (!hv && c->activator_sid != SH_SCRIPT_SPAWN_ID_NONE) hv = sh_script_handles_ref(c->activator_sid);
    if (ha) sh_script_push_entity(L, ha); else lua_pushnil(L);
    if (hv) sh_script_push_entity(L, hv); else lua_pushnil(L);
    lua_newtable(L);
    lua_pushstring(L, c->def_name ? c->def_name : "");     lua_setfield(L, -2, "def");
    lua_pushstring(L, c->class_name ? c->class_name : ""); lua_setfield(L, -2, "class");
    lua_pushstring(L, c->text ? c->text : "");             lua_setfield(L, -2, "text");
    return 3;
}

static int consume_sm_action(lua_State *L, int base, int nret, void *ud)
{
    sm_action_ctx *c = (sm_action_ctx *)ud;
    if (nret > 0 && lua_type(L, base) == LUA_TBOOLEAN && !lua_toboolean(L, base)) {
        c->cancel = 1;
        return 1; /* short-circuit */
    }
    return 0;
}

int sh_script_snapmap_action_check(uint32_t action_sid, uint32_t activator_sid,
                                   const char *def_name, const char *class_name,
                                   const char *text)
{
    sm_action_ctx c;
    if (!sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_SNAPMAP_ACTION)) return 1;
    c.action_sid = action_sid;
    c.activator_sid = activator_sid;
    c.def_name = def_name;
    c.class_name = class_name;
    c.text = text;
    c.cancel = 0;
    const sh_script_engine *e = sh_script_api_engine();
    void *action = e && e->resolve && action_sid != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(action_sid) : NULL;
    sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_BEFORE_SNAPMAP_ACTION, action, push_sm_action, consume_sm_action, &c);
    return !c.cancel;
}

/* ---- entity methods ---------------------------------------------------- */

static int l_link_encounter(lua_State *L)
{
    void *ai  = sh_script_api_entity(L, 1, "link_encounter", NULL);
    void *enc = sh_script_api_entity(L, 2, "link_encounter", NULL);
    int ok = (ai && enc && sh_script_api_kind(ai) == SH_SCRIPT_KIND_AI && g_sme && g_sme->link_encounter)
             ? g_sme->link_encounter(ai, enc) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_tl_play(lua_State *L)
{
    void *tl  = sh_script_api_entity(L, 1, "timeline_play", NULL);
    void *act = lua_isnoneornil(L, 2) ? NULL : sh_script_api_entity(L, 2, "timeline_play", NULL);
    int ok = (tl && g_sme && g_sme->timeline_play) ? g_sme->timeline_play(tl, act) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_tl_stop(lua_State *L)
{
    void *tl = sh_script_api_entity(L, 1, "timeline_stop", NULL);
    int ok = (tl && g_sme && g_sme->timeline_stop) ? g_sme->timeline_stop(tl) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_tl_pause(lua_State *L)
{
    void *tl = sh_script_api_entity(L, 1, "timeline_pause", NULL);
    int ok = (tl && g_sme && g_sme->timeline_pause) ? g_sme->timeline_pause(tl) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_tl_resume(lua_State *L)
{
    void *tl = sh_script_api_entity(L, 1, "timeline_resume", NULL);
    int ok = (tl && g_sme && g_sme->timeline_resume) ? g_sme->timeline_resume(tl) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_tl_seek(lua_State *L)
{
    void *tl = sh_script_api_entity(L, 1, "timeline_seek", NULL);
    int ms = (int)luaL_checkinteger(L, 2);
    int ok;
    if (ms < 0) ms = 0;
    ok = (tl && g_sme && g_sme->timeline_seek) ? g_sme->timeline_seek(tl, ms) : 0;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_tl_elapsed(lua_State *L)
{
    void *tl = sh_script_api_entity(L, 1, "timeline_elapsed", NULL);
    int ms = (tl && g_sme && g_sme->timeline_elapsed) ? g_sme->timeline_elapsed(tl) : -1;
    lua_pushinteger(L, ms);
    return 1;
}

#include "../../script_api_game.h"
#include "../../script_policy.h"

/* Most editor pin names are their entityDef without the snapmaps/ prefix.
 * The exceptions are the alternate spellings in snapEditorEntityDef. */
int sh_script_snapmap_pin(const char *pin, char *def, size_t cap)
{
    static const struct { const char *row, *def; } aliases[] = {
        { "action/ai_conductor/modify_difficulty", "action/ai_conductor/ai_difficulty_modifier" },
        { "action/ai_conductor/reset_difficulty", "action/ai_conductor/ai_difficulty_modifier_reset" },
        { "action/player/apply_player_restore_point", "action/player/apply_restore_point" },
        { "action/player/save_player_restore_point", "action/player/save_restore_point" },
        { "action/player/set_modifier", "action/player/apply_buff" },
        { "action/spawner/pickup_spawner_remove", "action/utils/pickup_spawner_remove" },
        { "action/spawner/pickup_spawner_remove_all", "action/utils/pickup_spawner_remove_all" },
        { "listener/world/matchl_started", "listener/world/match_started" }
    };
    size_t i;
    int len;
    if (!pin || !*pin) return 0;
    if (!_strnicmp(pin, "snapmaps/", 9)) pin += 9;
    for (i = 0; i < sizeof aliases / sizeof aliases[0]; ++i)
        if (!_stricmp(pin, aliases[i].row)) { pin = aliases[i].def; break; }
    len = snprintf(def, cap, "snapmaps/%s", pin);
    if (len < 0 || (size_t)len >= cap) return 0;
    for (i = 0; i < (size_t)len; ++i)
        if (def[i] >= 'A' && def[i] <= 'Z') def[i] += 'a' - 'A';
    return 1;
}

static void *wired_action(const sh_script_engine *e, void *ent, const char *def)
{
    int i, count = e->slots && e->slot_spawn_id ? e->slots() : 0;
    for (i = 0; i < count; ++i) {
        uint32_t id = e->slot_spawn_id(i);
        private_action *p;
        void *action = id != SH_SCRIPT_SPAWN_ID_NONE ? e->resolve(id) : NULL;
        if (!action || !g_sme->wired(action, def, ent)) continue;
        for (p = g_actions; p && p->id != id; p = p->next) {}
        if (!p || !p->configured) return action;
    }
    return NULL;
}

static int input_props(lua_State *L)
{
    void *action = lua_touserdata(L, 1);
    const char *cls = sh_script_reflect_class_of(action);
    if (!cls) return sh_script_refuse(L, "input could not read the action class");
    lua_pushnil(L);
    while (lua_next(L, 2)) {
        size_t len;
        const char *path = lua_type(L, -2) == LUA_TSTRING ? lua_tolstring(L, -2, &len) : NULL;
        if (!path || !len || strlen(path) != len)
            return sh_script_refuse(L, "input needs property names as text");
        sh_script_reflect_set(L, action, cls, path, lua_gettop(L), "input", 0, NULL);
        if (!lua_toboolean(L, -1)) return sh_script_refuse(L, "input could not set %s", path);
        lua_pop(L, 2);
    }
    return 0;
}

static int l_input(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    void *ent = sh_script_api_entity(L, 1, "input", NULL), *by = NULL, *action = NULL;
    const char *pin = sh_script_api_check_text(L, 2, "input", "a SnapMap input pin", SH_SCRIPT_TEXT_ANY);
    int props = !lua_isnoneornil(L, 4);
    char def[256];
    const sh_api_event_policy *policy = sh_script_snapmap_pin(pin, def, sizeof def)
        ? sh_policy_find(sh_policy_table_of(SH_POLICY_NODE), def) : NULL;
    if (!policy || !(policy->call & SH_API_CALL_RUN) || strncmp(def, "snapmaps/action/", 16))
        return sh_script_refuse(L, "input cannot send %s. %s", pin, policy && policy->reason ? policy->reason :
                                "Choose a stock input from the SnapMap node list.");
    if (props && !lua_istable(L, 4)) return sh_script_refuse(L, "input needs its properties in a table");
    if (!lua_isnoneornil(L, 3)) {
        by = sh_script_api_entity(L, 3, "input", NULL);
        if (!by) goto unavailable;
    }
    if (!ent || !e || !e->resolve || !g_sme || !g_sme->action_slot) goto unavailable;
    if (!props && g_sme->wired) action = wired_action(e, ent, def);
    if (!action) {
        float pos[3] = {0};
        const char *why = NULL;
        private_action *p;
        if (!e->spawn || !e->spawn_id || !e->is_class || !g_sme->add_target) goto unavailable;
        if (e->origin) e->origin(ent, pos);
        action = e->spawn(policy->name, pos, 0, &why);
        if (!action) return sh_script_refuse(L, "input could not create %s. %s", pin, why ? why : "Check the pin in the editor.");
        if (e->is_class(action, "idSnapMapAction") != 1 || e->spawn_id(action) == SH_SCRIPT_SPAWN_ID_NONE ||
            !(p = malloc(sizeof *p))) {
            sh_script_api_post(action, "remove", NULL, 0);
            goto unavailable;
        }
        /* The generic spawn queues show. Keep this implementation detail
         * hidden even if a stock action has an editor display model. */
        sh_script_api_post(action, "hide", NULL, 0);
        p->id = e->spawn_id(action);
        p->configured = props;
        p->next = g_actions;
        g_actions = p;
        if (props) {
            lua_pushcfunction(L, input_props);
            lua_pushlightuserdata(L, action);
            lua_pushvalue(L, 4);
            if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
                g_actions = p->next;
                free(p);
                sh_script_api_post(action, "remove", NULL, 0);
                return lua_error(L);
            }
        }
        g_sme->add_target(action, ent);
    }
    g_sme->action_slot(action, by);
    lua_pushboolean(L, 1);
    return 1;
unavailable:
    lua_pushboolean(L, 0);
    return 1;
}

static int push_wire(lua_State *L, void *raw)
{
    void **args = raw;
    sh_script_api_push_engine_entity(L, args[0]);
    sh_script_api_push_engine_entity(L, args[1]);
    return 2;
}

void sh_script_snapmap_wire(void *listener, void *activator)
{
    void *args[2] = { listener, activator };
    if (listener && sh_script_hook_active(SH_SCRIPT_HOOK_WIRE))
        sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_WIRE, listener, push_wire, NULL, args);
}

static int l_signal(lua_State *L)
{
    void *ent = sh_script_api_entity(L, 1, "signal", NULL), *by = NULL;
    const char *name = sh_script_api_check_text(L, 2, "signal", "the SnapMap event's name (such as \"logic_fired\")",
                                                SH_SCRIPT_TEXT_ANY);
    char *key;
    int number;
    if (!lua_isnoneornil(L, 3)) {
        if (!luaL_testudata(L, 3, "entity"))
            sh_script_refuse(L, "\"signal\" needs the activator as an entity, got %s", luaL_typename(L, 3));
        by = sh_script_api_entity(L, 3, "signal", NULL);
    }
    if (!(key = sh_script_signal_key(name))) return sh_script_refuse(L, "\"signal\" could not run: there was not enough memory");
    {
        const char *why = NULL;
        if (!sh_policy_signal_allows(key, SH_POLICY_WANT_RUN, &why)) {
            free(key);
            return sh_script_refuse(L, "\"signal\" cannot send %s: %s", name, why);
        }
    }
    number = sh_script_game_signal_number(key);
    free(key);
    if (number < 0) return sh_script_refuse(L, "\"signal\" found no SnapMap event named %s in the game", name);
    if (!ent) { lua_pushboolean(L, 0); return 1; }
    lua_pushboolean(L, sh_script_game_signal_fire(ent, number, by));
    return 1;
}

#include "script_api_snapmap.gen.h"

void sh_script_snapmap_register(void)
{
    if (g_sm_registered) return;
    g_sm_registered = 1;
    sh_world_register();
    sh_script_api_add_rows(k_api_snapmap, K_API_SNAPMAP_COUNT);
    sh_script_api_add_closer(sh_script_snapmap_reset);
}

/* ============================================================ engine side */
#ifndef SH_SCRIPT_PURE

typedef void    (*link_enc_fn)(void *ai, void *enc);
typedef void    (*run_action_fn)(void *action, void *ret_arg, void *activator);
typedef void    (*tl_start_fn)(void *tl_comp, void *activator);
typedef void    (*tl_reset_fn)(void *tl_comp);
typedef int32_t (*tl_elapsed_fn)(void *tl_comp);
typedef void    (*ent_active_fn)(void *ent, int flags);

static link_enc_fn   g_fn_link_enc;
static run_action_fn g_fn_run_action;
static void         *g_tramp_run_action;
static int           g_run_action_hooked;
static tl_start_fn   g_fn_tl_start;
static tl_reset_fn   g_fn_tl_reset;
static tl_elapsed_fn g_fn_tl_elapsed;
static ent_active_fn g_fn_become_active;
static ent_active_fn g_fn_become_inactive;

static int av_only(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

static int eng_link_encounter(void *ai, void *enc)
{
    const char *enc_cls, *ai_cls;
    const sh_script_engine *e;
    if (!ai || !enc) return 0;
    enc_cls = sh_script_reflect_class_of(enc);
    ai_cls = sh_script_reflect_class_of(ai);
    if (!enc_cls || !ai_cls || !sh_script_reflect_is_a(ai_cls, "idAI2")) return 0;
    if (sh_script_reflect_is_a(enc_cls, "idEncounterManager")) {
        if (!g_fn_link_enc) return 0;
        __try { g_fn_link_enc(ai, enc); return 1; }
        __except (av_only(GetExceptionCode())) { return 0; }
    }
    e = sh_script_api_engine();
    if (!e || !e->event) return 0;
    if (sh_script_reflect_is_a(enc_cls, "idPlaceableSnapAIEncounter")) {
        uint32_t ent_num = 0x4000u;
        sh_script_earg args[4] = {{0}}, ret = {0};
        __try {
            if (*(void *const *)((const uint8_t *)enc + 0xC98u) == ai) return 1;
            ent_num = *(const uint32_t *)((const uint8_t *)ai + 8u);
        } __except (av_only(GetExceptionCode())) { return 0; }
        if (ent_num >= 0x3FFEu) return 0;
        args[0].type = 'r'; args[0].p = enc;
        args[1].type = 'i'; args[1].i = (int)ent_num;
        args[2].type = 'i'; args[2].i = 0;
        args[3].type = 'i'; args[3].i = 0;
        if (!e->event(enc, "notice_EncounterAISpawned", args, 4, &ret, 0)) return 0;
        __try { return *(void *const *)((const uint8_t *)enc + 0xC98u) == ai; }
        __except (av_only(GetExceptionCode())) { return 0; }
    }
    if (sh_script_reflect_is_a(enc_cls, "idSnapMapGameEntity_Encounter")) {
        uint32_t ent_num = 0x4000u;
        sh_script_earg args[4] = {{0}}, ret = {0};
        __try {
            const uint8_t *list = *(const uint8_t *const *)((const uint8_t *)enc + 0xD08u);
            int num = *(const int *)((const uint8_t *)enc + 0xD10u);
            int i;
            if (list && num > 0 && num <= 256) {
                for (i = 0; i < num; i++) {
                    if (*(void *const *)(list + (size_t)i * 0x20u + 8u) == ai) return 1;
                }
            }
            ent_num = *(const uint32_t *)((const uint8_t *)ai + 8u);
        } __except (av_only(GetExceptionCode())) { return 0; }
        if (ent_num >= 0x3FFEu) return 0;
        args[0].type = 'r'; args[0].p = enc;
        args[1].type = 'i'; args[1].i = (int)ent_num;
        args[2].type = 'i'; args[2].i = 0;
        args[3].type = 'i'; args[3].i = 0;
        return e->event(enc, "notice_EncounterAISpawned", args, 4, &ret, 0) != 0;
    }
    return 0;
}

/* Only a Timeline has the component these calls reach into; any other entity is refused before its memory is
 * read as one. */
static int is_timeline(void *ent)
{
    const char *cls = ent ? sh_script_reflect_class_of(ent) : NULL;
    return cls && sh_script_reflect_is_a(cls, SH_API_KINDS[SH_API_KIND_TIMELINE].engine_class);
}

static int eng_tl_play(void *ent, void *activator)
{
    if (!g_fn_tl_start || !is_timeline(ent)) return 0;
    __try {
        paused_remove(ent);
        g_fn_tl_start((uint8_t *)ent + SH_TL_COMP_OFF, activator);
        if (g_fn_become_active) g_fn_become_active(ent, 2 /* TH_THINK */);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int eng_tl_stop(void *ent)
{
    if (!g_fn_tl_reset || !is_timeline(ent)) return 0;
    __try {
        paused_remove(ent);
        g_fn_tl_reset((uint8_t *)ent + SH_TL_COMP_OFF);
        if (g_fn_become_inactive) g_fn_become_inactive(ent, 2);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int eng_tl_elapsed(void *ent)
{
    int32_t ms = -1;
    if (!g_fn_tl_elapsed || !is_timeline(ent)) return -1;
    paused_tl *paused = *paused_slot(ent);
    if (paused) return paused->elapsed_ms;
    __try { ms = g_fn_tl_elapsed((uint8_t *)ent + SH_TL_COMP_OFF); }
    __except (av_only(GetExceptionCode())) { ms = -1; }
    return (int)ms;
}

static int eng_tl_pause(void *ent)
{
    int elapsed;
    if (!g_fn_become_inactive || !ent) return 0;
    elapsed = eng_tl_elapsed(ent);
    if (elapsed < 0) return 0;
    __try {
        if (!paused_set(ent, elapsed)) return 0;
        g_fn_become_inactive(ent, 2);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int eng_tl_seek(void *ent, int target_ms)
{
    const sh_script_engine *e = sh_script_api_engine();
    int now_ms = 0;
    if (!is_timeline(ent) || !e || !e->game_time_ms || !e->game_time_ms(&now_ms)) return 0;
    __try {
        uint8_t *comp = (uint8_t *)ent + SH_TL_COMP_OFF;
        uint8_t *tracks = *(uint8_t **)(comp + SH_TL_TRACKS_DATA_OFF);
        int32_t  ntracks = *(int32_t *)(comp + SH_TL_TRACKS_COUNT_OFF);
        int32_t *next_idx = *(int32_t **)(comp + SH_TL_NEXT_IDX_OFF);
        int i;
        paused_tl *paused = *paused_slot(ent);
        if (paused) paused->elapsed_ms = target_ms;
        *(int32_t *)(comp + SH_TL_START_TIME_OFF) = now_ms - target_ms;
        if (tracks && next_idx && ntracks > 0 && ntracks < 4096) {
            for (i = 0; i < ntracks; i++) {
                uint8_t *tr = tracks + (size_t)i * SH_TL_TRACK_STRIDE;
                uint8_t *evs = *(uint8_t **)(tr + SH_TL_TRACK_EVS_OFF);
                int32_t  nevs = *(int32_t *)(tr + SH_TL_TRACK_EV_CNT_OFF);
                int j = 0;
                if (evs && nevs > 0 && nevs < 4096) {
                    while (j < nevs && *(const int32_t *)(evs + (size_t)j * SH_TL_EVENT_STRIDE) < target_ms) j++;
                }
                next_idx[i] = j;
            }
        }
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

static int eng_tl_resume(void *ent)
{
    paused_tl *paused;
    if (!g_fn_become_active || !ent || !(paused = *paused_slot(ent))) return 0;
    if (!eng_tl_seek(ent, paused->elapsed_ms)) return 0;
    paused_remove(ent);
    __try {
        g_fn_become_active(ent, 2);
        return 1;
    } __except (av_only(GetExceptionCode())) { return 0; }
}

/* Never borrow a wire that would also activate a different receiver. */
static int eng_wired(void *action, const char *def, void *target)
{
    const sh_script_engine *e = sh_script_api_engine();
    if (!e->is_class || e->is_class(action, "idSnapMapAction") != 1) return 0;
    __try {
        const unsigned char *list = (const unsigned char *)action + 0x3f0;
        const uint32_t *ref = *(const uint32_t *const *)list;
        if (!ref || *(const int *)(list + 8) != 1) return 0;
        if (*(void *const *)(ref + 2) != target && e->resolve(*ref) != target) return 0;
        return sh_script_snapmap_matches(action, def);
    } __except (av_only(GetExceptionCode())) {}
    return 0;
}

typedef void (*action_fn)(void *, void *);

static void detour_wire(void *listener, void *activator)
{
    action_fn orig = (action_fn)sh_hook_site_original(SH_API_SITE_SNAPMAP_WIRE, listener);
    if (sh_script_on_owner_thread()) sh_script_snapmap_wire(listener, activator);
    orig(listener, activator);
}

static const char *place_wire(int kind)
{
    if (!sh_hook_site_place_with(SH_API_SITE_SNAPMAP_WIRE, detour_wire))
        return sh_hook_site_why(SH_API_SITE_SNAPMAP_WIRE);
    sh_hook_site_use(SH_API_SITE_SNAPMAP_WIRE, kind);
    return NULL;
}

static sh_script_snapmap_engine k_sm_engine = {
    eng_link_encounter,
    eng_tl_play,
    eng_tl_stop,
    eng_tl_pause,
    eng_tl_resume,
    eng_tl_seek,
    eng_tl_elapsed,
    eng_wired
};

static void extract_action_text(void *action, const char *cls, char *out, size_t cap)
{
    static const char *const k_fields[] = {
        "messageText", "message", "text", "voiceText", "displayText", "hudText", "stringParam", NULL
    };
    const sh_rf_host *h = sh_script_reflect_host();
    int i;
    out[0] = 0;
    if (!action || !cls || !h) return;
    for (i = 0; k_fields[i]; i++) {
        sh_rf_loc loc;
        char err[64];
        memset(&loc, 0, sizeof loc);
        if (!sh_rf_resolve(h, action, cls, k_fields[i], &loc, err, sizeof err) || !loc.addr) {
            sh_rf_loc_free(&loc);
            continue;
        }
        __try {
            const uint8_t *p = (const uint8_t *)loc.addr;
            /* snapStringParam_t embeds its literal idStr at +8; plain idStr has len at +8, data at +16 */
            const uint8_t *idstr = (loc.type && strstr(loc.type, "snapStringParam")) ? (p + 8u) : p;
            int32_t len = *(const int32_t *)(idstr + 8u);
            const char *data = *(const char *const *)(idstr + 16u);
            if (data && len > 0 && len < 4096) {
                size_t copy = (size_t)len < cap - 1 ? (size_t)len : cap - 1;
                memcpy(out, data, copy);
                out[copy] = 0;
            }
        } __except (av_only(GetExceptionCode())) {
            out[0] = 0;
        }
        sh_rf_loc_free(&loc);
        if (out[0]) return;
    }
}

static void detour_run_action(void *action, void *ret_arg, void *activator)
{
    run_action_fn orig = (run_action_fn)g_tramp_run_action;
    if (sh_script_hook_active(SH_SCRIPT_HOOK_BEFORE_SNAPMAP_ACTION) && sh_script_on_owner_thread()) {
        const sh_script_engine *e = sh_script_api_engine();
        uint32_t asid = (e && e->spawn_id && action) ? e->spawn_id(action) : SH_SCRIPT_SPAWN_ID_NONE;
        uint32_t vsid = (e && e->spawn_id && activator) ? e->spawn_id(activator) : SH_SCRIPT_SPAWN_ID_NONE;
        char def[160] = { 0 };
        char txt[512] = { 0 };
        const char *cls = NULL;
        if (e && e->def_name && action) e->def_name(action, def, sizeof def);
        cls = sh_script_reflect_class_of(action);
        extract_action_text(action, cls, txt, sizeof txt);
        if (!sh_script_snapmap_action_check(asid, vsid, def, cls, txt))
            return;
    }
    if (orig) orig(action, ret_arg, activator);
}

static void want_run_action_hook(void)
{
    if (g_run_action_hooked || !g_fn_run_action) return;
    g_tramp_run_action = hook_prepare((void *)g_fn_run_action, (void *)detour_run_action, SH_SM_RUN_ACTION_STOLEN);
    if (g_tramp_run_action && hook_commit(g_tramp_run_action) == B2_PATCH_OK) {
        g_run_action_hooked = 1;
        backend_log("SCRIPTS: SnapMap action hook (on.before_snapmap_action) installed");
    }
}

/* ---- Timeline dynamic player1..player8 target resolution hook ----------- */

typedef void (*tl_update_fn)(void *tl_comp);
static tl_update_fn g_fn_tl_update;
static void        *g_tramp_tl_update;
static int          g_tl_update_hooked;

static uint32_t live_player_spawn_id(void *ctx, int player_idx)
{
    const sh_script_engine *e = sh_script_api_engine();
    int slot, max_slots;
    (void)ctx;
    if (!e || !e->slot_spawn_id || !e->resolve || !e->kind || player_idx < 0 || player_idx >= 8)
        return SH_TL_SPAWN_ID_NONE;

    /* Fast path: DOOM 2016 allocates player1..player8 at entity slots 0..7. */
    {
        uint32_t sid = e->slot_spawn_id(player_idx);
        if (sid != SH_SCRIPT_SPAWN_ID_NONE) {
            void *ent = e->resolve(sid);
            if (ent && e->kind(ent) == SH_SCRIPT_KIND_PLAYER)
                return sid;
        }
    }

    /* Fallback: match entity name ("player1".."player8") across player slots. */
    max_slots = e->slots ? e->slots() : 16;
    if (max_slots > 32) max_slots = 32;
    for (slot = 0; slot < max_slots; slot++) {
        uint32_t sid = e->slot_spawn_id(slot);
        void *ent;
        const char *name = NULL;
        if (sid == SH_SCRIPT_SPAWN_ID_NONE) continue;
        ent = e->resolve(sid);
        if (!ent || e->kind(ent) != SH_SCRIPT_KIND_PLAYER) continue;
        __try {
            name = *(const char *const *)((const uint8_t *)ent + 0x388u);
            if (name && sh_tl_parse_player_target(name) == player_idx)
                return sid;
        } __except (av_only(GetExceptionCode())) {}
    }
    return SH_TL_SPAWN_ID_NONE;
}

static const sh_tl_player_resolver k_live_player_resolver = { NULL, live_player_spawn_id };

static tl_dyn_entry *tl_dyn_lookup_or_parse(void *comp, uint8_t *tracks, int32_t ntracks)
{
    int i, any_null = 0;
    tl_dyn_entry *slot = NULL;
    for (i = 0; i < g_ntl_dyn_cache; i++) {
        if (g_tl_dyn_cache[i].comp == comp) {
            if (g_tl_dyn_cache[i].tracks == tracks && g_tl_dyn_cache[i].ntracks == ntracks)
                return &g_tl_dyn_cache[i];
            slot = &g_tl_dyn_cache[i];
            break;
        }
    }
    if (!slot) {
        if (g_ntl_dyn_cache < TL_DYN_CACHE_MAX)
            slot = &g_tl_dyn_cache[g_ntl_dyn_cache++];
        else
            slot = &g_tl_dyn_cache[0];
    }
    memset(slot, 0, sizeof *slot);
    slot->comp = comp;
    slot->tracks = tracks;
    slot->ntracks = ntracks;
    for (i = 0; i < SH_TL_MAX_DYNAMIC_TRACKS; i++) slot->player_idx[i] = -1;

    /* Fast path for Vanilla Play: if every track already has a bound target pointer, skip decl parsing. */
    for (i = 0; i < ntracks && i < SH_TL_MAX_DYNAMIC_TRACKS; i++) {
        if (*(void **)(tracks + (size_t)i * SH_TL_TRACK_STRIDE + 8u) == NULL) {
            any_null = 1;
            break;
        }
    }
    if (!any_null) return slot;

    /* Recover owning idTarget_Timeline entity (comp - 0xC88) -> entityDef (+0x6D0) -> textSource (+0x38). */
    __try {
        uint8_t *ent = (uint8_t *)comp - SH_TL_COMP_OFF;
        uint8_t *decl = *(uint8_t **)(ent + 0x6D0u);
        if (decl) {
            const char *txt = *(const char *const *)(decl + 0x38u);
            int32_t tlen = *(const int32_t *)(decl + 0x40u);
            if (txt && tlen > 0 && tlen < 262144) {
                int cap = ntracks < SH_TL_MAX_DYNAMIC_TRACKS ? ntracks : SH_TL_MAX_DYNAMIC_TRACKS;
                slot->has_dynamic = sh_tl_extract_dynamic_tracks(txt, (size_t)tlen, slot->player_idx, cap) > 0;
            }
        }
    } __except (av_only(GetExceptionCode())) {
        slot->has_dynamic = 0;
    }
    return slot;
}

static void detour_tl_update(void *comp)
{
    tl_update_fn orig = (tl_update_fn)g_tramp_tl_update;
    if (comp) {
        __try {
            int32_t start_time = *(const int32_t *)((const uint8_t *)comp + SH_TL_START_TIME_OFF);
            if (start_time != -1) {
                uint8_t *tracks = *(uint8_t **)((uint8_t *)comp + SH_TL_TRACKS_DATA_OFF);
                int32_t ntracks = *(const int32_t *)((const uint8_t *)comp + SH_TL_TRACKS_COUNT_OFF);
                if (tracks && ntracks > 0 && ntracks <= 4096) {
                    tl_dyn_entry *e = tl_dyn_lookup_or_parse(comp, tracks, ntracks);
                    if (e && e->has_dynamic) {
                        int cap = ntracks < SH_TL_MAX_DYNAMIC_TRACKS ? ntracks : SH_TL_MAX_DYNAMIC_TRACKS;
                        (void)sh_tl_resolve_dynamic_targets(comp, e->player_idx, cap, &k_live_player_resolver);
                    }
                }
            }
        } __except (av_only(GetExceptionCode())) {}
    }
    if (orig) orig(comp);
}

int sh_script_snapmap_install(const uint8_t *module_base)
{
    sig_result r;
    int ok = 0;
    if (!module_base) return 0;
    if (sh_sig_resolve_id(module_base, SH_SIG_AiLinkToEncounter, &r) == SIG_OK) {
        g_fn_link_enc = (link_enc_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_SnapMapRunAction, &r) == SIG_OK) {
        g_fn_run_action = (run_action_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_TimelineStart, &r) == SIG_OK) {
        g_fn_tl_start = (tl_start_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_TimelineReset, &r) == SIG_OK) {
        g_fn_tl_reset = (tl_reset_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_TimelineGetElapsedTime, &r) == SIG_OK) {
        g_fn_tl_elapsed = (tl_elapsed_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_EntityBecomeActive, &r) == SIG_OK) {
        g_fn_become_active = (ent_active_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_EntityBecomeInactive, &r) == SIG_OK) {
        g_fn_become_inactive = (ent_active_fn)r.addr; ok++;
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_TimelineUpdate, &r) == SIG_OK) {
        g_fn_tl_update = (tl_update_fn)r.addr;
        if (!g_tl_update_hooked) {
            g_tramp_tl_update = hook_prepare((void *)g_fn_tl_update, (void *)detour_tl_update, SH_SM_TL_UPDATE_STOLEN);
            if (g_tramp_tl_update && hook_commit(g_tramp_tl_update) == B2_PATCH_OK) {
                g_tl_update_hooked = 1;
                backend_log("SCRIPTS: Timeline dynamic player1..player8 target hook installed");
            }
        }
    }
    if (sh_sig_resolve_id(module_base, SH_SIG_CompanionAddTarget, &r) == SIG_OK)
        k_sm_engine.add_target = (action_fn)r.addr;
    if (sh_sig_resolve_id(module_base, SH_SIG_SnapActionSlot, &r) == SIG_OK)
        k_sm_engine.action_slot = (action_fn)r.addr;
    sh_script_set_hook_place(SH_SCRIPT_HOOK_WIRE, place_wire);
    sh_script_snapmap_set_engine(&k_sm_engine);
    sh_script_snapmap_register();
    sh_script_set_hook_wanted(SH_SCRIPT_HOOK_BEFORE_SNAPMAP_ACTION, want_run_action_hook);
    if (ok >= 6)
        backend_log("SCRIPTS: SnapMap action, timeline & encounter-link API resolved");
    return ok >= 6;
}

#endif /* SH_SCRIPT_PURE */
