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

void sh_script_summon_register(void);
int main(void)
{
    sh_script_engine e = g_common;
    sh_script_summon_register();
    exercise(&e, "api = 1\non.think('ai/brute',function(d) "
        "local c,why=d:summon('ai/missing','head'); assert(c==nil and why); "
        "assert(not d:release_summon()); print('passed') end)\n");
    return g_fail;
}
