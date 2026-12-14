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

int main(void)
{
    sh_script_engine e = g_common;
    exercise(&e, "api = 1\n"
        "assert(fsm.condition('Ready',function() return true end))\n"
        "assert(fsm.snippet('Watch',function() end))\n"
        "assert(fsm.transition('Next',function() return false end))\n"
        "assert(fsm.state('Idle',{enter=function() end}))\n"
        "assert(not pcall(fsm.state,'Idle',{})); print('passed')\n");
    sh_script_set_realm(SH_API_REALM_CLIENT);
    exercise(&e, "api = 1\n"
        "for _,k in ipairs({'condition','snippet','transition','state'}) do\n"
        " local ok,why=pcall(fsm[k],'Ready',function() end)\n"
        " assert(not ok and why:find('\"fsm.'..k..'\" runs on the host; this peer is a client',1,true))\n"
        "end; print('passed')\n");
    sh_script_set_realm(SH_API_REALM_SERVER);
    return g_fail;
}
