/* Reuse the two-mod script harness, including the real entity resolver. */
#define main legacy_ai_suite
#include "script_api_ai_test.c"
#undef main
#include "script/api/ai/script_api_ai_internal.h"

static void exercise(sh_script_engine *e, const char *source)
{
    const char *log;
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(e);
    sh_script_api_register();
    sh_script_handles_set_resolver(e->resolve);
    CHECK(start(source));
    tick();
    log = log_of("aaaaaaaa");
    if (!strstr(log, "passed")) { printf("%s\n", log); CHECK(0); }
    sh_script_map_end();
    files_clear();
}

static uint8_t game_mem[0x49d500], session[8], lobby[0x4e40], user[64], player[0x4300];
static void *session_vt[105], *lobby_vt[82], *users[12], *active = session;
static int drops, commands, status = 6, pending;
static int count_users(void *l) { return *(int *)((uint8_t *)l + 0x4e28); }
static uint64_t *read_id(void *l, uint64_t *id, int i)
{
    CHECK(l == lobby && i == 0);
    memcpy(id, (uint8_t *)users[i] + 0x14, sizeof *id);
    return id;
}
static void *game_ptr(void) { return game_mem; }
static int playing(void *s) { return s == session ? status : 0; }
static void *current(void *s) { return s == session ? lobby : NULL; }
static uint8_t *bot_player(void *game, int i) { return game == game_mem && i == 3 ? player : NULL; }
static void add_cmd(const sh_ai_command *c)
{
    commands++;
    if (pending) CHECK(c->argc == 1);
    else CHECK(c->argc == 2 && !strcmp(c->argv[1], "2"));
    users[0] = user;
    user[0] = 0;  /* Only the lobby accessor decides which IDs are valid. */
    user[0x14] = 88;
    user[0x18] = 2;
    *(int *)(lobby + 0x4e28) = 1;
    if (pending) return;
    memcpy(game_mem + 0x49d494 + 3 * 8, user + 0x14, 8);
    *(void **)(player + 0x4288) = user;
}
static void drop_user(void *l, uint64_t id)
{
    CHECK(l == lobby && id == 0x200000058ull);
    *(int *)(lobby + 0x4e28) = 0;
    ++drops;
}
static void remove_cmd(const sh_ai_command *c)
{
    CHECK(c->argc == 2 && !strcmp(c->argv[1], "3"));
    drop_user(lobby, 0x200000058ull);
}

int main(void)
{
    sh_ai_bot_host ops = {&active, game_ptr, add_cmd, remove_cmd, bot_player};
    sh_script_engine e = g_common;
    *(void ***)session = session_vt;
    *(void ***)lobby = lobby_vt;
    *(void ***)(lobby + 0x4e20) = users;
    session_vt[11] = playing;
    session_vt[104] = current;
    lobby_vt[6] = count_users;
    lobby_vt[8] = read_id;
    lobby_vt[81] = drop_user;
    sh_ai_bot_set_host(&ops);
    sh_ai_bot_register(NULL);
    status = 5;
    exercise(&e, "api = 1\nassert(not bot.add()); print('passed')\n");
    CHECK(commands == 0);
    status = 6;
    pending = 1;
    exercise(&e, "api = 1\nlocal ok,i=bot.add(); assert(ok and i==nil)\n"
        "assert(bot.remove() and not bot.remove()); print('passed')\n");
    CHECK(commands == 1 && drops == 1);
    pending = 0;
    exercise(&e, "api = 1\nassert(not bot.remove())\n"
        "assert(not pcall(bot.add,{team=4})); assert(not pcall(bot.remove,12))\n"
        "local ok,i=bot.add(nil,{team=2}); assert(ok and i==3)\n"
        "assert(not bot.remove(4)); assert(bot.remove(i)); assert(not bot.remove())\n"
        "assert(bot.add({team=2})); print('passed')\n");
    CHECK(commands == 3 && drops == 3);
    return g_fail;
}
