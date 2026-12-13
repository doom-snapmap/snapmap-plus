// run-tests: ..\src\backend\script\api\render\script_api_render_combat.c ..\src\backend\script\api\ai\script_api_ai_summon.c
#include "script_api_entity_test.c"

int main(void)
{
    entity_setup();
    run("api=1\non.map_start(function() local a=ent(0)\n"
        " assert(math.abs(a:health_fraction()-2/3)<.001)\n"
        " assert(a:remove() and a:health_fraction()==nil) print('fraction') end)");
    if (!has(log_now(), "fraction")) printf("%s\n", stop_now());
    CHECK(has(g_log, "fraction"));
    entity_cases();
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    return g_fail;
}
