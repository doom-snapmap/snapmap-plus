#pragma once
#include "safe_read.h"

/* idCommonLocal owns the map's game. Its +0x240 accessor reads the current pointer
 * on both renderers. Never retain the result across callbacks or map changes. */
static __inline void *sh_common_game(const void *slot)
{
    typedef void *(*game_fn)(void *);
    __try {
        void *common = slot ? *(void *const *)slot : NULL;
        void **vt = common ? *(void ***)common : NULL;
        game_fn get = vt ? (game_fn)vt[0x240 / sizeof(void *)] : NULL;
        return get ? get(common) : NULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return NULL; }
}

/* RunFrame temporarily publishes its receiver, then restores the previous (often
 * empty) slot. Prefer that scoped game. Between callbacks during editor Play use
 * the map owner, never the last game observed by an earlier command. */
static __inline void *sh_current_game(const void *scoped, const void *common, int (*in_play)(void))
{
    void *game = NULL;
    if (scoped && sh_read_ptr(scoped, &game) && game) return game;
    if (in_play() != 1) return NULL;
    game = sh_common_game(common);
    /* Common still owns the departing instance during shutdown. Only borrow
     * a running map here (idGameLocal state 3, before shutdown sets 4 then 0). */
    int state;
    return game && sh_read_i32((uint8_t *)game + 0x29A1CC, &state) && state == 3 ? game : NULL;
}
