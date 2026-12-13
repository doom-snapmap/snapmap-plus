/* Exercise the production game resolver across a scoped callback, Play and map teardown. */
#include <assert.h>
#include "../src/backend/common_game.h"

static int play, reads;
static unsigned char world[0x29A1CC + sizeof(int)];
static void *current;
static int in_play(void) { return play; }
static void *map_game(void *common)
{
    (void)common;
    reads++;
    return current;
}

int main(void)
{
    void *methods[0x240 / sizeof(void *) + 1] = {0};
    void **vt = methods;
    void *common = &vt, *scoped = NULL;
    methods[0x240 / sizeof(void *)] = (void *)map_game;
    current = world;
    world[0x29A1CC] = 3;
    assert(!sh_current_game(&scoped, &common, in_play) && !reads);
    play = -1;
    assert(!sh_current_game(&scoped, &common, in_play) && !reads);
    play = 1;
    scoped = &play;
    assert(sh_current_game(&scoped, &common, in_play) == scoped && !reads);
    scoped = NULL;
    assert(sh_current_game(&scoped, &common, in_play) == world && reads == 1);
    world[0x29A1CC] = 4;
    assert(!sh_current_game(&scoped, &common, in_play));
    world[0x29A1CC] = 0;
    assert(!sh_current_game(&scoped, &common, in_play));
    world[0x29A1CC] = 3;
    current = NULL;
    assert(!sh_current_game(&scoped, &common, in_play));
    common = NULL;
    assert(!sh_current_game(&scoped, &common, in_play));
    return 0;
}
