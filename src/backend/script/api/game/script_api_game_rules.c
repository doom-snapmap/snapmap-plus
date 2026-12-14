/* Build 13954591. Resolve by receiver each time, including after a
 * callback. The challenge owns its player records, teams and rules. */
#include <windows.h>
#include <limits.h>
#include <stdlib.h>
#include <math.h>
#include "../../../config_json.h"
#include "../../script_api_game.h"
#include <string.h>
#include "game.h"
#include "../../script_api_reflect.h"
#ifndef SH_SCRIPT_PURE
#include "../../../engine_globals.h"
#include "../../../map_settings.h"
#include "../../script_source.h"
#endif

enum {
    WORLD_CHALLENGE = 0xb4bc8, WORLD_STATE = 0x2980e8,
    PLAYERS = 0x11a0, TEAMS = 0x3590, TEAM_GAME = 0x3570,
    PLAYER_SIZE = 0x2f0, TEAM_SIZE = 0x58, TEAM_SCORE = 0x48,
    SNAP_SCORE = 0xa0, TEAM = 0xa4, STATE = 0xb0, LOADOUT = 0xf0,
    ALSO_TEAM = 0x7889, GAME_FAILED = 0x3540,
    MAX_PLAYERS = 12, MAX_TEAMS = 6, TEAM_NONE_INDEX = 4,
    RESPAWNING = 15, STATE_MAX = 13, PLAYER_STATE_MAX = 18
};

typedef unsigned char byte_t;
typedef struct { byte_t *data; int count; } record_list;
typedef struct { unsigned id, serialized; byte_t *object; } managed_ref;
typedef void *(*access_fn)(void *);
typedef void (*state_fn)(void *, void *, int, int);
typedef void (*team_fn)(void *, void *, int, unsigned char);
typedef void (*score_fn)(void *, int, int);
typedef void (*team_score_fn)(void *, int, int, int);
typedef void (*loadout_fn)(void *, void *, void *, const record_list *);
typedef void (*game_over_fn)(void *);

#ifdef SH_SCRIPT_PURE
static access_fn access_challenge;
static int (*queue_restart)(const char *);
void sh_game_test_host(access_fn access, int (*queue)(const char *))
{
    access_challenge = access;
    queue_restart = queue;
}
#else
static int queue_restart(const char *line)
{
    typedef void (*buffer_fn)(void *, const char *);
    glb_status status;
    void **slot = (void **)glb_resolve((const uint8_t *)GetModuleHandleW(NULL), "cmd_system_slot", &status);
    void *cmd = slot ? *slot : NULL;
    buffer_fn buffer = (buffer_fn)game_slot(cmd, 10);
    if (!buffer || (void *)buffer != (void *)sh_sig_address(SH_SIG_BufferCommandText)) return 0;
    buffer(cmd, line);
    return 1;
}
#endif

/* A missing or unresolved reference makes the native accessor raise an
 * engine error. Only call it for a resolved, live Coop challenge. */
static byte_t *challenge(byte_t *world)
{
    const sh_script_engine *e = sh_script_api_engine();
    const managed_ref *ref;
#ifndef SH_SCRIPT_PURE
    access_fn access_challenge = (access_fn)sh_sig_address(SH_SIG_GameChallengeEntity);
#endif
    if (!world || !access_challenge || !e || !e->is_class) return NULL;
    ref = (const managed_ref *)(world + WORLD_CHALLENGE);
    if (!ref->object || ref->id == SH_SCRIPT_SPAWN_ID_NONE || ref->serialized != ref->id ||
        e->is_class(ref->object, "idGameChallenge_Coop") != 1) return NULL;
    return access_challenge(world) == ref->object ? ref->object : NULL;
}

int sh_game_challenge_active(void *object)
{
    return object && object == challenge(game_local());
}

static int l_challenge(lua_State *L)
{
    if (lua_gettop(L)) return sh_script_refuse(L, "game.challenge takes no arguments");
    sh_script_api_push_engine_entity(L, challenge(game_local()));
    return 1;
}

static int l_difficulty(lua_State *L)
{
    const sh_script_engine *e = sh_script_api_engine();
    int level;
    if (lua_gettop(L)) return sh_script_refuse(L, "\"game.difficulty\" takes no values; call it as game.difficulty()");
    if (e && e->difficulty && e->difficulty(&level)) lua_pushinteger(L, level);
    else lua_pushnil(L);
    return 1;
}

/* A declared default comes from the exact build supplying the scripts.
 * Preserve scalar types, including a choice's string key. */
static int push_setting(lua_State *L, const char *value)
{
    if (value && *value == '"') {
        size_t len = strlen(value), n;
        char *text = lua_newuserdatauv(L, len + 1, 0);
        if (sh_json_decode_string(value, len, text, len + 1, &n)) {
            lua_pushlstring(L, text, n);
            return 1;
        }
    } else if (value && (*value == '-' || (*value >= '0' && *value <= '9'))) {
        if (lua_stringtonumber(L, value) && isfinite(lua_tonumber(L, -1))) return 1;
    }
    return game_answer(L, value && !strcmp(value, "true"));
}

#ifdef SH_SCRIPT_PURE
static const char *(*read_setting)(const char *, const char *);
void sh_game_test_settings(const char *(*read)(const char *, const char *)) { read_setting = read; }
#endif

static int l_map_setting(lua_State *L)
{
    const char *key = sh_script_api_check_text(L, 1, "game.map_setting", "the setting ID", SH_SCRIPT_TEXT_ANY);
    const char *salt = sh_script_salt(L);
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "game.map_setting takes one setting ID");
#ifdef SH_SCRIPT_PURE
    if (read_setting) return push_setting(L, read_setting(salt, key));
    return game_answer(L, sh_script_game_map_setting(salt, key) == 1);
#else
    char *json = sh_map_settings_get_json(salt, key);
    int n = push_setting(L, json ? json : sh_script_source_setting_json(salt, key));
    free(json);
    return n;
#endif
}

static int int_arg(lua_State *L, int index, const char *name)
{
    lua_Integer n = lua_tointeger(L, index);
    if (!lua_isinteger(L, index) || n < INT_MIN || n > INT_MAX)
        return sh_script_refuse(L, "%s must be a signed 32-bit integer", name);
    return (int)n;
}

static int enum_arg(lua_State *L, int index, const char *type, int limit)
{
    long long value = -1;
    if (lua_isinteger(L, index)) value = lua_tointeger(L, index);
    else if (lua_type(L, index) == LUA_TSTRING) {
        const char *name = sh_script_api_check_text(L, index, "game", type, SH_SCRIPT_TEXT_ANY);
        if (!sh_script_enum_value(type, name, &value)) value = -1;
    }
    if (value < 0 || value >= limit)
        return sh_script_refuse(L, "Use a playable %s member", type);
    return (int)value;
}

static void options(lua_State *L, int index, const char *call)
{
    if (lua_gettop(L) > index || (!lua_isnoneornil(L, index) && !lua_istable(L, index)))
        sh_script_refuse(L, "%s takes an optional table as its last argument", call);
}

static int flag(lua_State *L, int index, const char *name)
{
    int value;
    if (!lua_istable(L, index)) return 0;
    lua_getfield(L, index, name);
    if (!lua_isnil(L, -1) && !lua_isboolean(L, -1))
        return sh_script_refuse(L, "%s needs true or false", name);
    value = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return value;
}

/* The authoritative value belongs to idGameLocal. A resolved challenge
 * reference identifies its lifetime even if the next one reuses its address. */
unsigned sh_game_match_state(byte_t *world, int *state)
{
    if (!challenge(world)) return SH_SCRIPT_SPAWN_ID_NONE;
    *state = *(int *)(world + WORLD_STATE);
    return ((const managed_ref *)(world + WORLD_CHALLENGE))->id;
}

static int l_state(lua_State *L)
{
    int state;
    if (lua_gettop(L)) return sh_script_refuse(L, "game.state takes no arguments");
    lua_pushstring(L, sh_game_match_state(game_local(), &state) != SH_SCRIPT_SPAWN_ID_NONE ?
        sh_script_enum_member_name("challengeState_t", state) : NULL);
    return 1;
}

static int l_set_state(lua_State *L)
{
    int state = enum_arg(L, 1, "challengeState_t", STATE_MAX);
    byte_t *world = game_local();
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "game.set_state takes one match state");
    if (!challenge(world)) return game_answer(L, 0);
    /* The native SetState target writes only the request. Think compares
     * it with lastHandledChallengeState and runs the transition once. */
    *(int *)(world + WORLD_STATE) = state;
    return game_answer(L, 1);
}

static int l_end_game(lua_State *L)
{
    byte_t *c;
    game_over_fn end;
    int failed;
    options(L, 1, "game.end_game");
    failed = flag(L, 1, "failed");
    c = challenge(game_local());
    end = (game_over_fn)game_slot(c, 302);
    if (!end || !sh_script_active()) return game_answer(L, 0);
    c[GAME_FAILED] = (byte_t)failed;
    end(c);
    return game_answer(L, 1);
}

static int restart_pending;

static void cancel_restart(void) { restart_pending = 0; }

/* Only a tick of the requesting map may submit the command. In particular,
 * a map_end handler cannot leave a command for the following map. */
static void flush_restart(void)
{
    if (!restart_pending) return;
    restart_pending = 0;
    if (sh_script_started() && challenge(game_local())) (void)queue_restart("restartmap\n");
}

static int l_restart_map(lua_State *L)
{
    if (lua_gettop(L)) return sh_script_refuse(L, "game.restart_map takes no arguments");
    if (!sh_script_active() || !challenge(game_local())) return game_answer(L, 0);
#ifdef SH_SCRIPT_PURE
    if (!queue_restart) return game_answer(L, 0);
#endif
    restart_pending = 1;
    return game_answer(L, 1);
}

/* PlayerData is not indexed by entity number. Score calls pass that
 * number, loadout takes the player itself, and state/team use its record. */
static byte_t *player_data(byte_t *c, void *player, int num)
{
    const record_list *list;
    if (!c || (!player && (unsigned)num >= MAX_PLAYERS)) return NULL;
    list = (const record_list *)(c + PLAYERS);
    if (!list->data || (unsigned)list->count > MAX_PLAYERS) return NULL;
    for (int i = 0; i < list->count; ++i) {
        byte_t *data = list->data + i * PLAYER_SIZE;
        const managed_ref *ref = (const managed_ref *)data;
        if (!ref->object || ref->id == SH_SCRIPT_SPAWN_ID_NONE || ref->id != ref->serialized) continue;
        if (player ? ref->object == player : *(int *)(ref->object + 8) == num) return data;
    }
    return NULL;
}

int sh_game_has_player(byte_t *c, void *player)
{
    return player_data(c, player, -1) != NULL;
}

void *sh_game_player_for_score(byte_t *c, int num)
{
    managed_ref *ref = (managed_ref *)player_data(c, NULL, num);
    return ref ? ref->object : NULL;
}

static byte_t *team_data(byte_t *c, int team)
{
    const record_list *list;
    if (!c) return NULL;
    list = (const record_list *)(c + TEAMS);
    if (!list->data || (unsigned)list->count > MAX_TEAMS || (unsigned)team >= (unsigned)list->count)
        return NULL;
    return list->data + team * TEAM_SIZE;
}

static int l_play_state(lua_State *L)
{
    void *p = sh_script_api_entity(L, 1, "play_state", NULL);
    byte_t *data = player_data(challenge(game_local()), p, -1);
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "play_state takes no arguments");
    lua_pushstring(L, data ? sh_script_enum_member_name("challengePlayerState_t", *(int *)(data + STATE)) : NULL);
    return 1;
}

static int play_state(lua_State *L, int respawn)
{
    const char *name = respawn ? "respawn" : "set_play_state";
    int state = respawn ? RESPAWNING : enum_arg(L, 2, "challengePlayerState_t", PLAYER_STATE_MAX);
    int ms = 0;
    void *p;
    byte_t *c, *data;
    state_fn set;
    if (respawn && lua_gettop(L) != 1) return sh_script_refuse(L, "respawn takes no arguments");
    if (!respawn) {
        options(L, 3, name);
        if (lua_istable(L, 3)) {
            lua_getfield(L, 3, "duration_ms");
            if (!lua_isnil(L, -1)) ms = int_arg(L, -1, "duration_ms");
            if (ms < 0) return sh_script_refuse(L, "duration_ms must be nonnegative");
            lua_pop(L, 1);
        }
    }
    p = sh_script_api_entity(L, 1, name, NULL);
    c = challenge(game_local());
    data = player_data(c, p, -1);
    set = (state_fn)game_slot(c, 320);
    if (!data || !set) return game_answer(L, 0);
    set(c, data, state, ms);
    return game_answer(L, 1);
}

static int l_set_play_state(lua_State *L) { return play_state(L, 0); }
static int l_respawn(lua_State *L) { return play_state(L, 1); }

int sh_game_set_team(void *player, int team)
{
    byte_t *c = challenge(game_local());
    byte_t *data = player_data(c, player, -1);
    team_fn set = (team_fn)game_slot(c, 460);
    if (!data || !set || (unsigned)team > TEAM_NONE_INDEX || !team_data(c, team)) return 0;
    /* The native reset flag also updates profile-backed statistics. */
    set(c, data, team, 0);
    return 1;
}

static int l_match_team(lua_State *L)
{
    void *p = sh_script_api_entity(L, 1, "match_team", NULL);
    byte_t *data = player_data(challenge(game_local()), p, -1);
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "match_team takes no arguments");
    lua_pushstring(L, data ? sh_script_enum_member_name("gameTeam_t", *(int *)(data + TEAM)) : NULL);
    return 1;
}

static int l_set_match_team(lua_State *L)
{
    int team = enum_arg(L, 2, "gameTeam_t", TEAM_NONE_INDEX + 1);
    void *p = sh_script_api_entity(L, 1, "set_match_team", NULL);
    if (lua_gettop(L) != 2) return sh_script_refuse(L, "set_match_team takes one team");
    return game_answer(L, sh_game_set_team(p, team));
}

static int l_score(lua_State *L)
{
    void *p = sh_script_api_entity(L, 1, "score", NULL);
    byte_t *data = player_data(challenge(game_local()), p, -1);
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "score takes no arguments");
    if (data) lua_pushinteger(L, *(int *)(data + SNAP_SCORE));
    else lua_pushnil(L);
    return 1;
}

static int change_score(lua_State *L, int add)
{
    int points = int_arg(L, 2, add ? "delta" : "score");
    int num, old, expected = 0, guard = 0;
    byte_t *p, *c, *data;
    score_fn fn;
    if (add) {
        options(L, 3, "add_score");
        if (lua_istable(L, 3)) {
            lua_getfield(L, 3, "expected_score");
            guard = !lua_isnil(L, -1);
            if (guard) expected = int_arg(L, -1, "expected_score");
            lua_pop(L, 1);
        }
    } else if (lua_gettop(L) != 2) return sh_script_refuse(L, "set_score takes one score");
    p = sh_script_api_entity(L, 1, add ? "add_score" : "set_score", NULL);
    c = challenge(game_local());
    data = player_data(c, p, -1);
    fn = (score_fn)game_slot(c, add ? 380 : 382);
    if (!data || !fn) return game_answer(L, 0);
    num = *(int *)(p + 8);
    if ((unsigned)num >= MAX_PLAYERS) return game_answer(L, 0);
    if (add && c[ALSO_TEAM] && c[TEAM_GAME] && !team_data(c, *(int *)(data + TEAM)))
        return game_answer(L, 0);
    old = *(int *)(data + SNAP_SCORE);
    if (guard && old != expected) return game_answer(L, 0);
    fn(c, num, points);
    data = player_data(challenge(game_local()), p, -1);
    if (!data) return game_answer(L, 0);
    lua_pushboolean(L, add ? !points || old != *(int *)(data + SNAP_SCORE) : points == *(int *)(data + SNAP_SCORE));
    lua_pushinteger(L, *(int *)(data + SNAP_SCORE));
    return 2;
}

static int l_add_score(lua_State *L) { return change_score(L, 1); }
static int l_set_score(lua_State *L) { return change_score(L, 0); }

static int l_team_score(lua_State *L)
{
    int team = enum_arg(L, 1, "gameTeam_t", TEAM_NONE_INDEX + 1);
    byte_t *data = team_data(challenge(game_local()), team);
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "game.team_score takes one team");
    if (data) lua_pushinteger(L, *(int *)(data + TEAM_SCORE));
    else lua_pushnil(L);
    return 1;
}

static int change_team_score(lua_State *L, int add)
{
    int team = enum_arg(L, 1, "gameTeam_t", TEAM_NONE_INDEX + 1);
    int points = int_arg(L, 2, add ? "delta" : "score");
    int num = -1;
    void *by = NULL;
    byte_t *c;
    team_score_fn fn;
    options(L, 3, add ? "game.add_team_score" : "game.set_team_score");
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "player");
        if (!lua_isnil(L, -1)) {
            by = sh_script_api_entity(L, -1, "team score", NULL);
            if (!by) return game_answer(L, 0);
        }
    }
    c = challenge(game_local());
    fn = (team_score_fn)game_slot(c, add ? 379 : 383);
    if (!fn || !team_data(c, team) || !c[TEAM_GAME]) return game_answer(L, 0);
    if (by) {
        if (!player_data(c, by, -1)) return game_answer(L, 0);
        num = *(int *)((byte_t *)by + 8);
        if ((unsigned)num >= MAX_PLAYERS) return game_answer(L, 0);
    }
    fn(c, num, team, points);
    return game_answer(L, 1);
}

static int l_add_team_score(lua_State *L) { return change_team_score(L, 1); }
static int l_set_team_score(lua_State *L) { return change_team_score(L, 0); }

static int l_loadout(lua_State *L)
{
    void *p = sh_script_api_entity(L, 1, "loadout", NULL);
    byte_t *data = player_data(challenge(game_local()), p, -1);
    if (lua_gettop(L) != 1) return sh_script_refuse(L, "loadout takes no arguments");
    lua_pushstring(L, data ? sh_script_reflect_name_of(*(void **)(data + LOADOUT)) : NULL);
    return 1;
}

static int l_set_loadout(lua_State *L)
{
    const char *name;
    byte_t *decl, *c;
    const record_list *unlocks;
    void *p;
    loadout_fn set;
    if (lua_gettop(L) != 2) return sh_script_refuse(L, "set_loadout takes one loadout name");
    name = sh_script_check_name(L, 2, "set_loadout", 1, NULL);
    decl = sh_script_decl_find("loadout", name);
    if (!decl) return game_answer(L, 0);
    /* idDeclLoadout.unlocks is already the idList<idUnlockedInventory>
     * slot 525 copies, including each item's vanity selections. */
    unlocks = (const record_list *)(decl + 0x78);
    if ((unsigned)unlocks->count > 12 || (unlocks->count && !unlocks->data)) return game_answer(L, 0);
    p = sh_script_api_entity(L, 1, "set_loadout", NULL);
    c = challenge(game_local());
    set = (loadout_fn)game_slot(c, 525);
    if (!set || !player_data(c, p, -1)) return game_answer(L, 0);
    set(c, p, decl, unlocks);
    return game_answer(L, 1);
}

#include "script_api_game_rules.gen.h"

void sh_game_register(void)
{
    sh_script_api_add_rows(k_api_game_rules, K_API_GAME_RULES_COUNT);
    sh_script_api_add_closer(cancel_restart);
    sh_script_api_add_ticker(flush_restart);
    sh_game_time_register();
    sh_game_hooks_register();
}
