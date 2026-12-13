/* Lazy game hooks. Only the script owner may follow a live challenge
 * reference. Both time phases run on the local simulation. */
#include <limits.h>
#include "game.h"
#include "../../script_api_reflect.h"
#ifndef SH_SCRIPT_PURE
#include "../../script_hook_sites.h"
#endif

typedef struct transition {
    void *player;
    int state;
    int duration_ms;
} transition;

static int push_state(lua_State *L, void *context)
{
    const transition *t = context;
    if (!t->player) {
        lua_pushstring(L, sh_script_enum_member_name("challengeState_t", t->state));
        return 1;
    }
    sh_script_api_push_engine_entity(L, t->player);
    lua_pushstring(L, sh_script_enum_member_name("challengePlayerState_t", t->state));
    lua_pushinteger(L, t->duration_ms);
    return 3;
}

static int watching(int kind)
{
    return sh_script_hook_active(kind) && sh_script_on_owner_thread() &&
           sh_script_realm() != SH_API_REALM_CLIENT;
}

void sh_game_state_changed(int state)
{
    transition t = { NULL, state, 0 };
    if (watching(SH_SCRIPT_HOOK_GAME_STATE))
        sh_script_hook_dispatch(SH_SCRIPT_HOOK_GAME_STATE, push_state, NULL, &t);
}

void sh_game_player_state(void *player, int state, int duration_ms)
{
    transition t = { player, state, duration_ms };
    if (player && watching(SH_SCRIPT_HOOK_PLAYER_STATE))
        sh_script_hook_dispatch_on(SH_SCRIPT_HOOK_PLAYER_STATE, player, push_state, NULL, &t);
}

static int push_score(lua_State *L, void *context)
{
    const game_award *a = context;
    sh_script_api_push_engine_entity(L, a->player);
    lua_pushinteger(L, a->delta);
    return 2;
}

static int filter_score(lua_State *L, int first, int count, void *context)
{
    game_award *a = context;
    if (count && lua_isboolean(L, first) && !lua_toboolean(L, first)) return 1;
    if (count && lua_isinteger(L, first)) {
        lua_Integer amount = lua_tointeger(L, first);
        if (amount >= INT_MIN && amount <= INT_MAX) a->delta = (int)amount;
    }
    return 0;
}

void sh_game_score_event(game_award *a, int kind)
{
    if (a->player && watching(kind))
        a->cancelled = sh_script_hook_dispatch_on(kind, a->player, push_score,
            kind == SH_SCRIPT_HOOK_BEFORE_SCORE ? filter_score : NULL, a);
}

#ifndef SH_SCRIPT_PURE
static void run_frame(unsigned char *world, void *commands, void *result)
{
    typedef void (*fn)(void *, void *, void *);
    sh_game_tick(world, SH_SCRIPT_HOOK_PRE_TICK);
    ((fn)sh_hook_site_original(SH_API_SITE_GAME_RUN_FRAME, world))(world, commands, result);
}

static void state_changed(void *challenge, int state)
{
    typedef void (*fn)(void *, int);
    ((fn)sh_hook_site_original(SH_API_SITE_GAME_STATE, challenge))(challenge, state);
    if (watching(SH_SCRIPT_HOOK_GAME_STATE) && sh_game_challenge_active(challenge))
        sh_game_state_changed(state);
}

static void player_state(void *challenge, unsigned char *data, int state, int ms)
{
    typedef void (*fn)(void *, void *, int, int);
    void *player = data && watching(SH_SCRIPT_HOOK_PLAYER_STATE) && sh_game_challenge_active(challenge)
                 ? *(void **)(data + 8) : NULL;
    ((fn)sh_hook_site_original(SH_API_SITE_GAME_PLAYER_STATE, challenge))(challenge, data, state, ms);
    if (player && sh_game_challenge_active(challenge) && sh_game_has_player(challenge, player))
        sh_game_player_state(player, state, ms);
}

static void award_score(void *challenge, int number, int points)
{
    typedef void (*fn)(void *, int, int);
    fn original = (fn)sh_hook_site_original(SH_API_SITE_GAME_SCORE, challenge);
    game_award award = { NULL, points, 0 };
    if ((watching(SH_SCRIPT_HOOK_BEFORE_SCORE) || watching(SH_SCRIPT_HOOK_SCORE)) &&
        sh_game_challenge_active(challenge))
        award.player = sh_game_player_for_score(challenge, number);
    if (!award.player) {
        original(challenge, number, points);
        return;
    }
    sh_game_score_event(&award, SH_SCRIPT_HOOK_BEFORE_SCORE);
    if (award.cancelled || !award.delta || !sh_game_challenge_active(challenge) ||
        sh_game_player_for_score(challenge, number) != award.player) return;
    original(challenge, number, award.delta);
    if (sh_game_challenge_active(challenge) && sh_game_player_for_score(challenge, number) == award.player)
        sh_game_score_event(&award, SH_SCRIPT_HOOK_SCORE);
}

static const struct { int kind; unsigned site; void *callback; } sites[] = {
    { SH_SCRIPT_HOOK_PRE_TICK, SH_API_SITE_GAME_RUN_FRAME, run_frame },
    { SH_SCRIPT_HOOK_GAME_STATE, SH_API_SITE_GAME_STATE, state_changed },
    { SH_SCRIPT_HOOK_PLAYER_STATE, SH_API_SITE_GAME_PLAYER_STATE, player_state },
    { SH_SCRIPT_HOOK_BEFORE_SCORE, SH_API_SITE_GAME_SCORE, award_score },
    { SH_SCRIPT_HOOK_SCORE, SH_API_SITE_GAME_SCORE, award_score }
};

static const char *place(int kind)
{
    for (size_t i = 0; i < sizeof sites / sizeof *sites; i++)
        if (sites[i].kind == kind && !sh_hook_site_place_with(sites[i].site, sites[i].callback))
            return sh_hook_site_why(sites[i].site);
    return NULL;
}
#endif

void sh_game_hooks_register(void)
{
#ifndef SH_SCRIPT_PURE
    for (size_t i = 0; i < sizeof sites / sizeof *sites; i++)
        sh_script_set_hook_place(sites[i].kind, place);
#endif
}
