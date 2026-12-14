/* The simulation group clock and the host pause lifecycle. */
// run-tests: ..\src\backend\script\script_api_game.c
#define main other_game_tests
#include "script_api_game_test.c"
#undef main
#include "script/api/game/game.h"

static unsigned char world[0x520000];
static void *tv[50];
static int available = 1, paused, hz = 60;

static void *singleton(const sh_script_singleton *s, const char **name)
{
    if (!available || s->kind != SH_API_KIND_GAME_LOCAL) return NULL;
    if (name) *name = s->root_class;
    return world;
}

static void pause_world(void *m) { CHECK(m == world + 0x49d210); paused = 1; }
static void resume_world(void *m) { CHECK(m == world + 0x49d210); paused = 0; }
static unsigned char is_paused(void *m) { (void)m; return (unsigned char)paused; }
static int frame(void *m) { (void)m; return 73; }
static int rate(void *m, int group) { CHECK(m == world + 0x49d210 && group == 2); return group == 2 ? hz : 208; }
static float elapsed(void *m, int group) { (void)m; CHECK(group == 1); return 5.5f; }
static float step(void *m, int group) { (void)m; CHECK(group == 1); return 0.125f; }
static float real(void *m) { (void)m; return 9.5f; }

static void exercise(const char *body)
{
    run(body);
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) printf("%s\n", stop_now());
    CHECK(sh_script_status(SALT) == SH_SCRIPT_RUNNING);
}

static void test_clock(void)
{
    exercise("api = 1\n"
        "assert(game.frame()==73 and game.frame_time()==0.125 and game.real_time()==9.5 and game.tick_rate()==60)\n"
        "assert(not game.is_paused() and game.set_paused(true) and game.is_paused())\n"
        "assert(not pcall(game.frame,1) and not pcall(game.set_paused,1))\n"
        "assert(game.set_paused(false) and not game.is_paused() and game.set_paused(true))\n"
        "local n=0; on.pre_tick('pre',function(dt,t) assert(dt==0.125 and t==5.5); n=n+1 end)\n"
        "on.tick('post',function(dt,t) if n==0 then return end; assert(n==1 and dt==0.125 and t==5.5); print('ticked') end)\n");
    sh_game_tick(world, SH_SCRIPT_HOOK_PRE_TICK);
    sh_script_tick(5.125, 0.125);
    CHECK(paused && has(log_now(), "ticked"));
    sh_script_map_end();
    CHECK(!paused);
    sh_script_set_remote_peers(one_remote);
    exercise("api = 1\nassert(not game.set_paused(true))\n");
    sh_script_set_remote_peers(NULL);
    available = 0;
    exercise("api = 1\nassert(game.frame()==nil and game.is_paused()==nil and not game.set_paused(true))\n");
    available = 1;
}

int main(void)
{
    sh_script_api_set_engine(&g_engine_fake);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_set_singleton_resolver(singleton);
    *(void ***)(world + 0x49d210) = tv;
    tv[5] = pause_world; tv[6] = resume_world; tv[7] = is_paused;
    tv[23] = rate; tv[24] = frame; tv[28] = elapsed; tv[33] = step; tv[35] = real;
    test_clock();
    hz = 120;
    exercise("api=1\nassert(game.tick_rate()==120 and not pcall(game.tick_rate,1))\n");
    tv[23] = NULL;
    exercise("api=1\nassert(game.tick_rate()==nil and game.frame()==73)\n");
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    printf("script_api_game_time_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail;
}
