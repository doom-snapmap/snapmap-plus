/* Build 13954591. Only call these helpers on a resolved idAI2 or idPlayer.
 * A downed player is still a live entity for scripts and revive logic. */
#ifndef SH_AI_TARGET_H
#define SH_AI_TARGET_H

#include "../../../cheatkeep.h"
#include "script_api_ai.h"

#define SH_AI_ACTION_TARGET 0x25080u
#define SH_AI_PENDING_TARGET 0x25098u
#define SH_AI_ENEMY_LOCK 0x25068u
#define SH_AI_PLAYER_LIFE 0x27d70u

typedef void (*sh_ai_assign_fn)(void *, void *);

static inline int sh_ai_target_live(const unsigned char *p, int player)
{
    typedef unsigned char (*alive_fn)(const void *);
    void **vt;
    if (!p || p[0x3dc] || (p[0x3ea] & 1) || *(const int *)(p + 0xb7c) == 5) return 0;
    if (player) {
        /* Spectating, incapacitated, pending/waiting for respawn, hidden or noTarget. */
        unsigned char flags = p[SH_PLAYER_CHEAT_FLAGS_OFF];
        if ((p[0xce46] & 0x60) || p[0xb281] || p[0xb282] || p[0xb283] ||
            (flags & 1) || sh_player_flags_no_target(flags)) return 0;
    }
    if (!(*(const float *)(p + (player ? 0x43bb8 : 0x2b290) + 0x1c) > 0)) return 0;
    /* IsAlive dispatches both IsDead and IsDying, including AI death states. */
    vt = *(void **const *)p;
    return vt && vt[219] && ((alive_fn)vt[219])(p);
}

/* Use the engine's thread-safe pointer writer for all three handles. The
 * pending selection belongs to the previous decision, never the new one. */
static inline void sh_ai_commit_target(unsigned char *ai, void *target, uint32_t previous,
                                       sh_ai_assign_fn assign)
{
    uint32_t enemy = *(uint32_t *)(ai + SH_AI_OFF_ENEMY);
    uint32_t action = *(uint32_t *)(ai + SH_AI_ACTION_TARGET);
    /* Match by spawn id even if the old handle no longer resolves. Preserve
     * scripted look points, helpers and independently owned move orders. */
    for (int i = 0; i < 5; ++i) {
        unsigned char *slot = ai + (i == 4 ? SH_AI_OFF_ACTION_ENTITY : 0xdfe0u + 0xec0u * i);
        uint32_t id = *(uint32_t *)slot;
        if (id == SH_AI_REL_NO_ENTITY || (id != enemy && id != action && id != previous)) continue;
        assign(slot, i == 4 ? NULL : target);
        if (i != 4) slot[0xebb] = 0;
    }
    assign(ai + SH_AI_PENDING_TARGET, NULL);
    assign(ai + SH_AI_ACTION_TARGET, target);
    assign(ai + SH_AI_OFF_ENEMY, target);
    ai[SH_AI_ENEMY_LOCK] = 0;
}

#endif
