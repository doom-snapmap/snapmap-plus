/* Native entity calls, build 13954591. The script engine supplies both the
 * vtable and the class check, including in the offline engine fixture. */
#ifndef SH_SCRIPT_ENTITY_OPS_H
#define SH_SCRIPT_ENTITY_OPS_H

#include <windows.h>
#include <float.h>
#include "../../script_event_bus.h"
#ifndef SH_SCRIPT_PURE
#include "../../../signatures.h"
#include "../../../entity.h"
#include "../../../companion_engine.h"
#include "../../script_hook_sites.h"
#endif

static void entity_options(lua_State *L, int idx, const char *call, const char *keys)
{
    if (!lua_istable(L, idx)) sh_script_refuse(L, "%s expects an options table", call);
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        const char *s = sh_script_api_check_text(L, -2, call, "an option name", SH_SCRIPT_TEXT_ANY);
        size_t n = strlen(s);
        const char *key = keys;
        for (;;) {
            size_t len = strcspn(key, " ");
            if (len == n && !memcmp(s, key, len)) break;
            if (!key[len]) sh_script_refuse(L, "%s has no option named %s", call, s);
            key += len + 1;
        }
        lua_pop(L, 1);
    }
}

static int entity_option(lua_State *L, int idx, const char *name)
{
    lua_pushstring(L, name);
    if (lua_rawget(L, idx) != LUA_TNIL) return 1;
    lua_pop(L, 1);
    return 0;
}

static const char *filter_name(lua_State *L, const char *name)
{
    const char *s;
    if (!entity_option(L, 1, name)) return NULL;
    s = sh_script_api_check_text(L, -1, "entity.all", name, SH_SCRIPT_TEXT_ANY);
    lua_pop(L, 1);
    return s;
}

typedef unsigned char (*entity_pair_query)(void *, void *);
typedef void (*entity_action)(void *);
typedef int (*entity_read_int)(void *);
typedef void (*entity_write_int)(void *, int);
typedef void (*entity_force)(void *, void *, int, const float *, const float *);
typedef int (*entity_state)(void *, void *, const void *);
typedef unsigned char (*entity_eligible)(void *, void *, const void *, int, void *);
typedef unsigned char (*entity_try)(void *, void *, int);
typedef unsigned char (*entity_purchase)(void *, void *, void *);

static void **entity_table(void *ent)
{
    const sh_script_engine *e = sh_script_api_engine();
    return ent && e && e->vtable_of ? (void **)e->vtable_of(ent) : NULL;
}

static int entity_fault(unsigned long code)
{
    return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}

/* A focus query takes an idFocusTrace and an OUT idCrosshairInfo. Neither
 * can be replaced by a position or borrowed from a player's live HUD.
 * Snap doors and use triggers write the two idStrs, even on a refusal. */
typedef struct entity_focus {
    float start[3], close[3], end[3], distance;
    unsigned char close_enough, pad[7];
    uint32_t id, serialized;
    void *target, *next, *prev;
    unsigned char traces[0x98];
} entity_focus;

typedef struct entity_feedback {
    uint64_t values[8], text[6], extra[6];
} entity_feedback;

static int entity_use_check(void *ent, void *by, int *state)
{
    const sh_script_engine *e = sh_script_api_engine();
    void **vt = entity_table(ent);
    entity_focus trace = { 0 };
    entity_feedback info = { 0 };
    int ok = 0;
#ifndef SH_SCRIPT_PURE
    entity_action init = (entity_action)sh_sig_address(SH_SIG_DefaultIdStrCtor);
    entity_action drop = (entity_action)sh_sig_address(SH_SIG_IdStrDtor);
    if (!init || !drop) return 0;
#endif
    if (!by || !vt || !vt[180] || !vt[181] || !e->spawn_id || !e->origin ||
        !e->origin(by, trace.start) || !e->origin(ent, trace.end)) return 0;
    memcpy(trace.close, trace.end, sizeof trace.close);
    trace.distance = hypotf(hypotf(trace.end[0] - trace.start[0], trace.end[1] - trace.start[1]),
                            trace.end[2] - trace.start[2]);
    trace.id = trace.serialized = e->spawn_id(ent);
    trace.target = ent;
    __try {
        *state = ((entity_state)vt[180])(ent, by, &trace);
        if (*state <= 0) return 0;
#ifndef SH_SCRIPT_PURE
        init(info.text);
        init(info.extra);
        __try {
#endif
            ok = ((entity_eligible)vt[181])(ent, by, &trace, *state, &info);
#ifndef SH_SCRIPT_PURE
        } __finally {
            drop(info.extra);
            drop(info.text);
        }
#endif
    } __except (entity_fault(GetExceptionCode())) { ok = 0; }
    return ok;
}

static int entity_do_use(void *ent, void *by, int mode, int secondary)
{
    const sh_script_engine *e = sh_script_api_engine();
    void **vt = entity_table(ent);
    int ok = 0, state = 0;
    if (!vt || !by || !vt[mode]) return 0;
    __try {
        if (mode == 202) {
            /* TryPurchaseUse casts argument three to idMenuManager_DesignSystems.
             * The station owns both managers and checks the purchase itself. */
            if (e->is_class && e->is_class(ent, "idDesignSystemsEntity") == 1) {
                void *menu = *(void **)((uint8_t *)ent + (secondary ? 0x4338 : 0x4330));
                if (menu) ok = ((entity_purchase)vt[202])(ent, by, menu);
            }
        } else if (mode == 201) {
            if (entity_use_check(ent, by, &state))
                ok = ((entity_try)vt[201])(ent, by, state);
        } else {
            ok = ((entity_pair_query)vt[mode])(ent, by);
        }
    } __except (entity_fault(GetExceptionCode())) { ok = 0; }
    return ok;
}

/* team is a gameTeam_t, including TEAM_NONE and TEAM_SPECTATOR. MAX
 * is the upper bound of the enum, never a team index. */
static const char *const entity_teams[] = {
    "TEAM_INVALID", "TEAM_ONE", "TEAM_TWO", "TEAM_THREE", "TEAM_FOUR", "TEAM_NONE", "TEAM_SPECTATOR"
};

static const char *entity_team_name(int team)
{
    return team >= -1 && team < 6 ? entity_teams[team + 1] : NULL;
}

static int entity_team_arg(lua_State *L, int idx)
{
    if (lua_type(L, idx) == LUA_TSTRING) {
        const char *name = sh_script_api_check_text(L, idx, "set_team", "the team", SH_SCRIPT_TEXT_ANY);
        for (int i = -1; i < 6; ++i) if (!strcmp(name, entity_team_name(i))) return i;
    } else if (lua_type(L, idx) == LUA_TNUMBER && lua_isinteger(L, idx)) {
        lua_Integer v = lua_tointeger(L, idx);
        if (v >= -1 && v < 6) return (int)v;
    }
    return sh_script_refuse(L, "\"set_team\" needs a gameTeam_t member such as TEAM_ONE");
}

static int entity_responds(void *ent, const char *event, int base_only)
{
    void **vt = entity_table(ent);
    const void *def = NULL;
    int ok = 0;
#ifdef SH_SCRIPT_PURE
    char format[32];
    const sh_script_engine *e = sh_script_api_engine();
    if (e->event_format && e->event_format(event, format, sizeof format)) def = event;
#else
    const sh_script_event_bus_ops *ops = sh_script_event_bus_ops_get();
    if (ops && ops->find_def) def = ops->find_def(event);
#endif
    if (vt && def) {
        entity_pair_query f = (entity_pair_query)vt[base_only ? 5 : 6];
        __try { if (f) ok = f(ent, (void *)def); }
        __except (entity_fault(GetExceptionCode())) { ok = 0; }
    }
    return ok;
}

#endif
