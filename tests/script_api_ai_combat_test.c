// run-tests: ..\src\backend\script\api\render\script_api_render_combat.c
#define main legacy_combat_suite
#include "script_api_combat_test.c"
#undef main

int main(void)
{
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "ent", t_ent);
    sh_script_api_set_engine(&k_engine);
    sh_script_api_install(NULL, 0, NULL);
    sh_script_combat_set_engine(&k_combat);
    sh_script_combat_register();
    sh_script_handles_set_resolver(h_resolve);
    run("api = 1\non.spawn('ai/brute',function(d)\n"
        "assert(d:pain()==nil); assert(d:twitch_response({{10,0.5}})); "
        "assert(d:twitch_response({})); print('combat passed') end)\n");
    CHECK(has(log_now(), "combat passed"));
    sh_script_map_end();
    return g_fail;
}
