/* SnapMap rules and clocks. Resolve each object from the current map on use. */
#ifndef SH_SCRIPT_GAME_DOMAIN_H
#define SH_SCRIPT_GAME_DOMAIN_H

#include "../../script_api_common.h"

void sh_game_register(void);
void sh_game_time_register(void);
void sh_game_hooks_register(void);
int sh_game_set_team(void *player, int team);

static inline unsigned char *game_local(void)
{
    return sh_script_handle_object(SH_API_KIND_GAME_LOCAL, 0, NULL);
}

static inline void *game_slot(void *object, unsigned slot)
{
    void **vt = object ? *(void ***)object : NULL;
    return vt ? vt[slot] : NULL;
}

static inline int game_answer(lua_State *L, int ok)
{
    lua_pushboolean(L, ok);
    return 1;
}

typedef struct game_award {
    void *player;
    int delta;
    int cancelled;
} game_award;

void sh_game_tick(unsigned char *world, int kind);
unsigned sh_game_match_state(unsigned char *world, int *state);
void sh_game_poll_state(unsigned char *world);
void sh_game_player_state(void *player, int state, int duration_ms);
void sh_game_score_event(game_award *award, int kind);
int sh_game_has_player(unsigned char *challenge, void *player);
void *sh_game_player_for_score(unsigned char *challenge, int num);
int sh_game_challenge_active(void *challenge);

#ifdef SH_SCRIPT_PURE
void sh_game_test_settings(const char *(*read)(const char *, const char *));
void sh_game_test_host(void *(*access)(void *), int (*queue)(const char *));
#endif
#endif
